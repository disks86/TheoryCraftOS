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

// MIPI DSI on Broxton and Gemini Lake (document 12.15.2) against the model of tests/FakeIntelDisplaySklBxtDsi.hpp: the generated
// register offsets, every computed value worked by hand (DSI pixel clock and burst ratio, PLL ratio and limits per platform, the PLL
// control word, the Broxton escape dividers, the Gemini Lake one-hot dividers, the byte-clock counts, the port registers), the packet
// FIFOs (short and long, LP and HS, routing, full FIFOs), reads (maximum return size, answers, silence), DPI special packets, the
// enable order on Broxton and Gemini Lake (cold and warm), command mode, dual link, every failure with its undo, and the disable.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeIntelDisplaySklBxtDsi.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeIntelDisplaySklBxtDsi;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform) {
  DisplayInfo info;
  info.platform = platform;
  info.version = platform == Platform::GeminiLake ? 10 : platform == Platform::Broxton ? 9 : 11;
  info.pipe_mask = 0x7;
  info.transcoder_mask = 0x1F;
  info.port_mask = 0x7;
  return info;
}

VbtMipiConfig config_888(uint8_t lanes = 4) {
  VbtMipiConfig c;
  c.lane_count = lanes;
  c.pixel_format = DsiPixelFormat::Rgb888;
  c.video_mode = DsiVideoMode::NonBurstSyncPulse;
  c.prepare_cnt = 0x0C, c.clk_zero_cnt = 0x30, c.trail_cnt = 0x0A, c.exit_zero_cnt = 0x12;
  c.hs_tx_timeout = 0x3FFFFF, c.lp_rx_timeout = 0xFFFF, c.turn_around_timeout = 0x14, c.device_reset_timer = 0xFFFF;
  c.master_init_timer = 0x7D0, c.lp_byte_clk = 6, c.hl_switch_cnt = 0x2E, c.clk_lane_switch_cnt = 0x00360019, c.dbi_bw_timer = 0x820;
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

// ------------------------------------------------------------------ registers
void test_registers() {
  using namespace bxtdsi;
  CHECK(MipiDeviceReady(0) == 0x6B000 && MipiDeviceReady(1) == 0x6B800);
  CHECK(MipiCtrl(0) == 0x6B104 && MipiCtrl(1) == 0x6B904);
  CHECK(BxtMipiPortCtrl(0) == 0x6B0C0 && BxtMipiPortCtrl(1) == 0x6B8C0);
  CHECK(BxtMipiTransHactive(1) == 0x6B8F8 && BxtMipiTransVtotal(0) == 0x6B100);
  CHECK(MipiLpGenData(0) == 0x6B064 && MipiHsGenCtrl(1) == 0x6B870 && MipiGenFifoStat(0) == 0x6B074);
  CHECK(MipiReadDataReturn(1, 3) == 0x6B924 && MipiTlpxTimeCount(0) == 0x6B0A4 && MipiClkLaneTiming(0) == 0x6B098);
  CHECK(kBxtPDsiRegulatorCfg == 0x160020 && kBxtPDsiRegulatorTxCtrl == 0x160054 && kBxtMipiBase == 0x60000);
  CHECK(kDpiEnable.mask() == 0x80000000u && kAfeLatchout.mask() == 0x20000u && kLpOutputHold.mask() == 0x10000u);
  CHECK(kUlpsStateEnter == 4u && kUlpsStateExit.mask() == 2u && kBxtPipeSelectMask.mask() == 0x380u);
  CHECK(kVidModeFormatMask.mask() == 0x780u && kCmdModeDataWidth8Bit == 0x6000u && kBxtPixelOverlapCntMask.mask() == 0x3C00u);
  CHECK(kGlkPhyStatusPortReady.mask() == 0x80000000u && kGlkMipiioResetReleased.mask() == 0x10000000u && kGlkMipiioPortPowered.mask() == 2u);
}

// ------------------------------------------------------------------ values
void test_rates_and_pll() {
  BxtDsiRates r;
  CHECK(bxt_dsi_rates(config_888(), mode_1080p(), &r) == DsiStatus::Ok && r.pixel_clock_khz == 148500 && r.burst_percent == 100);
  // Burst: ratio ceil(1000000 x 100 / 891000) = 113, pixel clock ceil(148500 x 113 / 100) = 167805.
  VbtMipiConfig b = config_888();
  b.video_mode = DsiVideoMode::Burst;
  b.target_burst_khz = 1'000'000;
  CHECK(bxt_dsi_rates(b, mode_1080p(), &r) == DsiStatus::Ok && r.burst_percent == 113 && r.pixel_clock_khz == 167805);
  b.target_burst_khz = 800'000;   // below the bit rate
  CHECK(bxt_dsi_rates(b, mode_1080p(), &r) == DsiStatus::BadConfig);
  VbtMipiConfig bad = config_888();
  bad.lane_count = 5;
  CHECK(bxt_dsi_rates(bad, mode_1080p(), &r) == DsiStatus::BadConfig);
  bad = config_888();
  bad.pixel_format = DsiPixelFormat::Unknown;
  CHECK(bxt_dsi_rates(bad, mode_1080p(), &r) == DsiStatus::BadConfig);

  // PLL: rate 891000, ratio ceil(1782000 / 19200) = 93, link 93 x 9600 = 892800.
  BxtDsiPll p;
  CHECK(bxt_dsi_pll(info_of(Platform::Broxton), config_888(), 148500, 1, &p) == DsiStatus::Ok);
  CHECK(p.ratio == 93 && p.ctl == (93u | 1u << 8) && p.link_khz == 892800);
  CHECK(bxt_dsi_pll(info_of(Platform::Broxton), config_888(), 148500, 3, &p) == DsiStatus::Ok && p.ctl == (93u | 1u << 8 | 1u << 10));
  CHECK(bxt_dsi_pll(info_of(Platform::GeminiLake), config_888(), 148500, 2, &p) == DsiStatus::Ok && p.ctl == (93u | 1u << 8 | 1u << 10));
  // Ratio 38 (<= 50): PVD ratio 1 on Broxton only.
  CHECK(bxt_dsi_pll(info_of(Platform::Broxton), config_888(), 60000, 1, &p) == DsiStatus::Ok && p.ratio == 38 &&
        p.ctl == (38u | 1u << 8 | 1u << 16));
  CHECK(bxt_dsi_pll(info_of(Platform::GeminiLake), config_888(), 60000, 1, &p) == DsiStatus::Ok && p.ctl == (38u | 1u << 8));
  // Limits: 32 is below 0x22; 125 is Broxton's maximum and above Gemini Lake's 0x6F.
  CHECK(bxt_dsi_pll(info_of(Platform::Broxton), config_888(), 50000, 1, &p) == DsiStatus::BadConfig);
  CHECK(bxt_dsi_pll(info_of(Platform::Broxton), config_888(), 200000, 1, &p) == DsiStatus::Ok && p.ratio == 125);
  CHECK(bxt_dsi_pll(info_of(Platform::GeminiLake), config_888(), 200000, 1, &p) == DsiStatus::BadConfig);
  CHECK(bxt_dsi_pll(info_of(Platform::Broxton), config_888(), 201000, 1, &p) == DsiStatus::BadConfig);
  CHECK(bxt_dsi_pll(info_of(Platform::IceLake), config_888(), 148500, 1, &p) == DsiStatus::NotSupported);
  CHECK(bxt_dsi_pll(info_of(Platform::Broxton), config_888(), 148500, 0, &p) == DsiStatus::BadConfig);
}

void test_escape_clocks() {
  // Link 892800: TX ceil(44.64) - 1 = 44, RX ceil(5.952) - 1 = 5 (lower 1, upper 1), 8x/3 = 2.
  const uint32_t a = 44u << 26 | 1u << 21 | 2u << 19 | 1u << 16;
  const uint32_t c = 44u << 10 | 1u << 5 | 2u << 3 | 1u;
  CHECK(bxt_mipi_clock_ctl(0, 892800, 1) == a);
  CHECK(bxt_mipi_clock_ctl(0, 892800, 2) == c);
  CHECK(bxt_mipi_clock_ctl(0xFFFFFFFFu, 892800, 1) == (a | (0xFFFFFFFFu & ~0xFC7B0000u)));   // port C's fields and reserved bits kept
  CHECK(bxt_mipi_clock_ctl_cleared(a | c, 2) == a && bxt_mipi_clock_ctl_cleared(a | c, 3) == 0);
  // Link 1200000: TX 59, RX 7 (lower 3, upper 1).
  CHECK(bxt_mipi_clock_ctl(0, 1'200'000, 1) == (59u << 26 | 1u << 21 | 2u << 19 | 3u << 16));
  // Gemini Lake: link 892800 -> div1 round(446400 / 20000) = 22 -> first ceil(22/4) = 6, second ceil(22/6) = 4.
  GlkEscClock g = glk_esc_clock(892800);
  CHECK(g.first == 6 && g.second == 4 && g.div1 == 0x20 && g.div2 == 0x8);
  g = glk_esc_clock(326400);   // div1 8: 8 and 1
  CHECK(g.first == 8 && g.second == 1 && g.div1 == 0x80 && g.div2 == 0x1);
  g = glk_esc_clock(1'200'000);   // div1 30: ceil(30/4) = 8, ceil(30/8) = 4
  CHECK(g.first == 8 && g.second == 4);
  g = glk_esc_clock(700'000);     // div1 round(17.5) = 18: ceil(18/2) = 9, 2
  CHECK(g.first == 9 && g.second == 2 && g.div1 == 0x100 && g.div2 == 0x2);
  g = glk_esc_clock(2'400'000);   // div1 60: 10 and 6
  CHECK(g.first == 10 && g.second == 6 && g.div1 == 0x200);
  g = glk_esc_clock(4'800'000);   // div1 120: 10 and min(12, 10)
  CHECK(g.first == 10 && g.second == 10 && g.div2 == 0x200);
}

void test_port_values() {
  BxtDsiOutput o;
  o.config = config_888();
  o.mode = mode_1080p();
  o.pipe = 1;
  BxtDsiPortValues v;
  CHECK(bxt_dsi_byte_count(1920, 24, 4, 100) == 1440 && bxt_dsi_byte_count(88, 24, 4, 100) == 66 && bxt_dsi_byte_count(1, 18, 3, 100) == 1);
  CHECK(bxt_dsi_byte_count(1920, 24, 4, 113) == 1628 && bxt_dsi_byte_count(10, 24, 0, 100) == 0);
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::Ok);
  CHECK(v.pipe_select == 0x80 && v.dphy == (0x12u << 24 | 0x0Au << 16 | 0x30u << 8 | 0x0Cu));
  CHECK(v.resolution == (1080u << 16 | 1920u) && v.trans_hactive == 1920 && v.trans_vactive == 1080 && v.trans_vtotal == 1124);
  CHECK(v.hactive == 1440 && v.hfp == 66 && v.hsync == 33 && v.hbp == 111 && v.vfp == 4 && v.vsync == 5 && v.vbp == 36);
  CHECK(v.func_prg == (4u | 4u << 7));
  CHECK(v.hs_tx_timeout == 0x3FFFFF && v.lp_rx_timeout == 0xFFFF && v.turn_around == 0x14 && v.reset_timer == 0xFFFF && v.init_count == 0x7D0);
  CHECK(v.eot_disable == (1u << 8 | 1u << 9));
  CHECK(v.hl_switch == 0x2E && v.lp_byteclk == 6 && v.clk_lane_switch == 0x00360019 && v.dbi_bw == 0x820);
  CHECK(v.video_format == (1u | 1u << 2 | 1u << 4));
  CHECK(v.port_ctrl_bits == 0 && v.overlap == 0);
  // Command mode, EOT disabled, clock stop, RGB565 (dithering), sync events / burst formats.
  o.config.command_mode = true;
  o.config.eot_disabled = true;
  o.config.clock_stop = true;
  o.config.pixel_format = DsiPixelFormat::Rgb565;
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::Ok);
  CHECK(v.func_prg == (4u | 3u << 13) && v.eot_disable == (1u | 2u | 1u << 8) && v.video_format == 0 && v.port_ctrl_bits == (1u << 25));
  o.config = config_888();
  o.config.video_mode = DsiVideoMode::NonBurstSyncEvents;
  CHECK(bxt_dsi_port_values(info_of(Platform::GeminiLake), o, &v) == DsiStatus::Ok && (v.video_format & 3u) == 2);
  o.config.video_mode = DsiVideoMode::Unknown;
  CHECK(bxt_dsi_port_values(info_of(Platform::GeminiLake), o, &v) == DsiStatus::BadConfig);
  // Dual link front/back with 4 pixels of overlap: half lines plus overlap; Broxton lane configuration A; Gemini Lake pipe B: B.
  o.config = config_888();
  o.config.dual_link = 1;
  o.config.pixel_overlap = 4;
  o.ports = 3;
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::Ok);
  CHECK(v.resolution == (1080u << 16 | 964u) && v.hactive == bxt_dsi_byte_count(964, 24, 4, 100) && v.hfp == bxt_dsi_byte_count(44, 24, 4, 100));
  CHECK(v.overlap == (4u << 10) && v.port_ctrl_bits == 1u && v.trans_hactive == 1920);
  CHECK(bxt_dsi_port_values(info_of(Platform::GeminiLake), o, &v) == DsiStatus::Ok && v.port_ctrl_bits == 2u);
  o.pipe = 0;
  CHECK(bxt_dsi_port_values(info_of(Platform::GeminiLake), o, &v) == DsiStatus::Ok && v.port_ctrl_bits == 1u);
  o.config.dual_link = 2;   // pixel alternate
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::Ok && v.port_ctrl_bits == (1u << 26 | 1u) && v.overlap == 0);
  // Failures: dual link without both ports, a pipe D, a bad mode, not this platform, a resolution field overflow.
  o.ports = 1;
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::BadConfig);
  o.config.dual_link = 0;
  o.pipe = 3;
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::NotSupported);
  o.pipe = 0;
  o.mode.hsync_start = 1900;
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::BadMode);
  o.mode = mode_1080p();
  CHECK(bxt_dsi_port_values(info_of(Platform::IceLake), o, &v) == DsiStatus::NotSupported);
  o.mode.hdisplay = 70000, o.mode.hblank_start = 70000, o.mode.hsync_start = 70010, o.mode.hsync_end = 70020, o.mode.htotal = 70100;
  CHECK(bxt_dsi_port_values(info_of(Platform::Broxton), o, &v) == DsiStatus::BadMode);
}

// ------------------------------------------------------------------ the command interface
void test_host() {
  using namespace bxtdsi;
  FakeIntelDisplaySklBxtDsi m;
  IntelDisplaySklBxtDsiHost host(m.r, m.time);
  // A DCS short write (one byte) in LP on port A; a DCS long write of five bytes in HS.
  const uint8_t one[1] = {0x29};
  CHECK(host.dcs_write(0, ConstByteView(one), false));
  CHECK(m.sent.size() == 1 && m.sent[0].lp && m.sent[0].ctrl == (0x29u << 8 | 0x05u));
  const uint8_t five[5] = {0xB0, 1, 2, 3, 4};
  CHECK(host.dcs_write(0, ConstByteView(five), true));
  CHECK(m.sent.size() == 2 && !m.sent[1].lp && m.sent[1].ctrl == (5u << 8 | 0x39u) &&
        m.sent[1].payload == std::vector<uint32_t>{0x030201B0u, 0x04u});
  const uint8_t two[2] = {0x51, 0x80};
  CHECK(host.dcs_write(0, ConstByteView(two), false) && m.sent[2].ctrl == (0x8051u << 8 | 0x15u));
  CHECK(!host.dcs_write(0, ConstByteView(), false));
  // Virtual channel and a generic short write with no parameters.
  DsiPacket g;
  g.data_type = dsidt::kGenericShortWrite0;
  g.virtual_channel = 2;
  CHECK(host.send(0, g) == DsiStatus::Ok && m.sent.back().ctrl == (2u << 6 | 0x03u));
  const uint8_t three[3] = {1, 2, 3};
  g.payload = ConstByteView(three);
  CHECK(host.send(0, g) == DsiStatus::TooLong);
  // Routing: only port C active, a packet for port A goes to C; port C itself.
  host.set_active(2);
  CHECK(host.dcs_write(0, ConstByteView(one), false) && m.sent.back().port == 1);
  CHECK(host.dcs_write(1, ConstByteView(one), false) && m.sent.back().port == 1);
  host.set_active(3);
  CHECK(host.dcs_write(0, ConstByteView(one), false) && m.sent.back().port == 0);
  // Full FIFOs: the payload or the header never goes.
  m.fifo_full = true;
  const size_t before = m.sent.size();
  CHECK(host.send(0, g) != DsiStatus::Ok);
  DsiPacket l;
  l.data_type = dsidt::kDcsLongWrite;
  l.payload = ConstByteView(five);
  CHECK(host.send(0, l) == DsiStatus::FifoTimeout && m.sent.size() == before);
  m.fifo_full = false;

  // Reads: maximum return size once per size, the request, the answer from the LP data FIFO.
  m.answer = {0x9C};
  uint8_t out1[1] = {};
  CHECK(host.dcs_read(0, 0x0A, ByteView(out1)) && out1[0] == 0x9C);
  std::vector<drivertest::FakeBxtDsiPacket> a = m.on(0);
  CHECK(a.size() >= 2 && a[a.size() - 2].ctrl == (1u << 8 | 0x37u) && a.back().ctrl == (0x0Au << 8 | 0x06u) && a.back().lp);
  const size_t after_first = m.sent.size();
  CHECK(host.dcs_read(0, 0x0B, ByteView(out1)) && m.sent.size() == after_first + 1);
  m.answer = {1, 2, 3, 4, 5, 6};
  uint8_t out6[6] = {};
  CHECK(host.dcs_read(0, 0xA1, ByteView(out6)) && out6[0] == 1 && out6[5] == 6);
  CHECK(m.sent[m.sent.size() - 2].ctrl == (6u << 8 | 0x37u));
  CHECK(!(m.r.peek(MipiIntrStat(0)) & kGenReadDataAvail.mask()));   // cleared after the read
  m.panel_silent = true;
  CHECK(!host.dcs_read(0, 0x0A, ByteView(out6)));
  CHECK(host.read(0, dsidt::kGenericRead1, ConstByteView(one), ByteView(out1)) == DsiStatus::NoResponse);
  m.panel_silent = false;
  uint8_t big[33] = {};
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(one), ByteView(big)) == DsiStatus::TooLong);
  CHECK(host.read(0, dsidt::kDcsShortWrite0, ConstByteView(one), ByteView(out1)) == DsiStatus::BadConfig);
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(three), ByteView(out1)) == DsiStatus::BadConfig);
  // A stale "data available" from before is not taken for the answer.
  m.r.poke_bits(MipiIntrStat(0), kGenReadDataAvail.mask());
  m.panel_silent = true;
  CHECK(host.read(0, dsidt::kDcsRead, ConstByteView(one), ByteView(out6)) == DsiStatus::NoResponse);
  m.panel_silent = false;

  // DPI special packets: LP unless HS, SPL_PKT_SENT awaited.
  CHECK(host.dpi_command(0, kTurnOn.mask(), false) == DsiStatus::Ok && m.r.peek(MipiDpiControl(0)) == 0x42);
  CHECK(host.dpi_command(1, kShutdown.mask(), true) == DsiStatus::Ok && m.r.peek(MipiDpiControl(1)) == 0x01);
  m.dpi_silent = true;
  CHECK(host.dpi_command(0, kTurnOn.mask(), false) == DsiStatus::FifoTimeout);
  m.dpi_silent = false;
  CHECK(host.wait_fifo_empty(0) == DsiStatus::Ok);
  m.drain_stuck = true;
  CHECK(host.wait_fifo_empty(0) == DsiStatus::FifoTimeout);
}

// ------------------------------------------------------------------ enable and disable
struct Panel final : IBxtDsiHooks, IDsiPanelHooks {
  std::vector<std::string>* log;
  std::string fail;
  explicit Panel(std::vector<std::string>* l) : log(l) {}
  bool step(const std::string& s) {
    log->push_back(s);
    return s != fail;
  }
  bool backlight(bool on) override { return step(on ? "bl+" : "bl-"); }
  bool gpio(const MipiElement& e) override { return step(std::string("seq") + std::to_string(e.gpio_number)); }
  bool i2c(const MipiElement&) override { return step("i2c"); }
  bool spi(const MipiElement&) override { return step("spi"); }
  bool pmic(const MipiElement&) override { return step("pmic"); }
};

std::string seq(MipiSequence s) { return "seq" + std::to_string(uint32_t(s)); }

// Version 3 streams: every sequence logs itself as a GPIO element numbered by the sequence; Init OTP also sends a DCS long write.
struct Sequences {
  std::vector<uint8_t> streams[uint32_t(MipiSequence::Count)];
  VbtMipiSequences seq;
  Sequences() {
    seq.version = 3;
    for (uint32_t i = 1; i < uint32_t(MipiSequence::Count); ++i) {
      streams[i] = {uint8_t(MipiElementType::Gpio), 3, 0, uint8_t(i), 1, 0};
      seq.sequence[i] = ConstByteView(streams[i].data(), streams[i].size());
    }
    streams[uint32_t(MipiSequence::InitOtp)] = {uint8_t(MipiElementType::SendPacket), 8, 0, 0x39, 4, 0, 0xB0, 1, 2, 3,
                                                uint8_t(MipiElementType::Gpio), 3, 0, 2, 1, 0};
    seq.sequence[uint32_t(MipiSequence::InitOtp)] = ConstByteView(streams[2].data(), streams[2].size());
  }
};

struct Bench {
  FakeIntelDisplaySklBxtDsi m;
  IntelDisplaySklBxtDsiHost host{m.r, m.time};
  Panel panel{&m.events};
  Sequences s;
  IntelDisplaySklMipiSequences runner{host, m.time, s.seq, panel};
  DisplayInfo info;
  IntelDisplaySklBxtDsi dsi;
  explicit Bench(Platform p) : info(info_of(p)), dsi(m.r, m.time, info, host, runner, panel) {}
  int at(const std::string& e) const { return m.index(e); }
  bool before(const std::string& a, const std::string& b) const { return at(a) >= 0 && at(b) >= 0 && at(a) < at(b); }
};

BxtDsiOutput output(uint8_t ports = 1) {
  BxtDsiOutput o;
  o.config = config_888();
  o.ports = ports;
  o.mode = mode_1080p();
  if (ports == 3) o.config.dual_link = 1, o.config.pixel_overlap = 4;
  return o;
}

void test_enable_broxton_video() {
  using namespace bxtdsi;
  Bench b(Platform::Broxton);
  const BxtDsiOutput o = output();
  CHECK(b.dsi.enable(o) == DsiStatus::Ok && b.dsi.enabled());
  // 1. PLL control, escape dividers, enable and lock.
  CHECK(b.m.r.peek(kDsiPllCtl) == (93u | 1u << 8) && (b.m.r.peek(kDsiPllEnable) & (kPllDoEnable | kPllLocked)) == (kPllDoEnable | kPllLocked));
  CHECK(b.m.r.peek(kMipiClockCtl) == (44u << 26 | 1u << 21 | 2u << 19 | 1u << 16));
  // 2. Reset control and the regulator.
  CHECK((b.m.r.peek(kGtDispPwron) & 4u) && b.m.r.peek(kBxtPDsiRegulatorCfg) == 1 && b.m.r.writes_to(kBxtPDsiRegulatorTxCtrl) == std::vector<uint64_t>{0});
  // 3. The port registers (before the panel powers up on Broxton).
  CHECK(b.m.r.peek(MipiDphyParam(0)) == (0x12u << 24 | 0x0Au << 16 | 0x30u << 8 | 0x0Cu) && b.m.r.peek(MipiIntrEn(0)) == 0xFFFFFFFFu);
  CHECK(b.m.r.peek(MipiDpiResolution(0)) == (1080u << 16 | 1920u) && b.m.r.peek(MipiHactiveAreaCount(0)) == 1440);
  CHECK(b.m.r.peek(BxtMipiTransVtotal(0)) == 1124 && b.m.r.peek(MipiDsiFuncPrg(0)) == (4u | 4u << 7));
  CHECK(b.m.r.peek(MipiInitCount(0)) == 0x7D0 && b.m.r.peek(MipiInitCount(1)) == 0x7D0);   // single link: the unused port's too
  CHECK(b.m.r.peek(MipiEotDisable(0)) == (3u << 8) && b.m.r.peek(MipiVideoModeFormat(0)) == 0x15 && b.m.r.read_count(MipiTlpxTimeCount(0)) == 0);
  CHECK(b.m.r.writes_to(MipiTlpxTimeCount(0)).empty() && b.m.r.peek(MipiClkLaneSwitchTimeCnt(0)) == 0x00360019);
  // 4-10 in order.
  CHECK(b.before("pll-on", "prepare0") && b.before("prepare0", seq(MipiSequence::PowerOn)));
  CHECK(b.before(seq(MipiSequence::PowerOn), seq(MipiSequence::DeassertReset)));
  CHECK(b.before(seq(MipiSequence::DeassertReset), "ready0=0") && b.before("ready0=0", "ready0=1"));
  CHECK(b.before("ready0=1", seq(MipiSequence::InitOtp)) && b.before(seq(MipiSequence::InitOtp), "dpi0=66"));
  CHECK(b.before("dpi0=66", seq(MipiSequence::DisplayOn)) && b.before(seq(MipiSequence::DisplayOn), "bl+"));
  CHECK(b.before("bl+", seq(MipiSequence::BacklightOn)));
  CHECK((b.m.r.peek(BxtMipiPortCtrl(0)) & (kDpiEnable.mask() | kLpOutputHold.mask())) == (kDpiEnable.mask() | kLpOutputHold.mask()));
  CHECK(!(b.m.r.peek(BxtMipiPortCtrl(0)) & kDitheringEnable.mask()));
  CHECK(b.m.on(0).size() == 1 && b.m.on(0)[0].ctrl == (4u << 8 | 0x39u));   // the Init OTP packet
  CHECK(!b.m.event("ready1=1") && !b.m.event("prepare1"));
  // The panel-on delay (50 x 100 µs) and 100 ms after TURN_ON passed.
  CHECK(b.m.time.now_us() >= 5000 + 100'000);
  CHECK(b.dsi.enable(o) == DsiStatus::BadConfig);   // already on

  // Disable: backlight, SHUTDOWN, the port, unprepare, Display Off, LP-00, regulator, PLL, reset, power.
  b.m.events.clear();
  CHECK(b.dsi.disable(o) == DsiStatus::Ok && !b.dsi.enabled());
  CHECK(b.before(seq(MipiSequence::BacklightOff), "bl-") && b.before("bl-", "dpi0=65"));
  CHECK(b.before("dpi0=65", "ready0=0") && b.before("ready0=0", "ready0=1") && b.before("ready0=1", seq(MipiSequence::DisplayOff)));
  CHECK(b.before(seq(MipiSequence::DisplayOff), "ready0=5") && b.before("ready0=5", "ready0=3"));
  CHECK(b.before("ready0=3", "pll-off") && b.before("pll-off", seq(MipiSequence::AssertReset)));
  CHECK(b.before(seq(MipiSequence::AssertReset), seq(MipiSequence::PowerOff)));
  CHECK(!(b.m.r.peek(BxtMipiPortCtrl(0)) & (kDpiEnable.mask() | kLpOutputHold.mask())) && b.m.r.peek(MipiDeviceReady(0)) == 0);
  CHECK(!(b.m.r.peek(kGtDispPwron) & 4u) && b.m.r.peek(kBxtPDsiRegulatorTxCtrl) == 1 && !(b.m.r.peek(kDsiPllEnable) & kPllLocked));
  CHECK(b.m.r.peek(kMipiClockCtl) == 0 && b.m.r.peek(MipiEotDisable(0)) == 2u && (b.m.r.peek(MipiDsiFuncPrg(0)) & 0x780u) == 0);
  CHECK(b.dsi.disable(o) == DsiStatus::Ok);   // off already: nothing
  // Enabling again waits out the power cycle delay (500 x 100 µs) since the power went off.
  const uint64_t t0 = b.m.time.now_us();
  CHECK(b.dsi.enable(o) == DsiStatus::Ok && b.m.time.now_us() - t0 >= 50'000);
}

void test_enable_dual_and_command() {
  using namespace bxtdsi;
  Bench b(Platform::Broxton);
  BxtDsiOutput o = output(3);
  o.config.pixel_format = DsiPixelFormat::Rgb666;
  CHECK(b.dsi.enable(o) == DsiStatus::Ok);
  CHECK(b.m.r.peek(kDsiPllCtl) & (1u << 10));
  for (uint8_t p = 0; p < 2; ++p) {
    const uint32_t port = uint32_t(b.m.r.peek(BxtMipiPortCtrl(p)));
    CHECK((port & (kDpiEnable.mask() | kDitheringEnable.mask() | 3u | (1u << 26))) == (kDpiEnable.mask() | kDitheringEnable.mask() | 1u));
    CHECK((b.m.r.peek(MipiCtrl(p)) & kBxtPixelOverlapCntMask.mask()) == (4u << 10));
    CHECK(b.m.event("dpi" + std::to_string(p) + "=66") && b.m.event("ready" + std::to_string(p) + "=1"));
  }
  CHECK(b.m.r.peek(kMipiClockCtl) != 0 && (b.m.r.peek(kMipiClockCtl) & 0xFFFFu) != 0);   // both ports' dividers
  CHECK(b.dsi.disable(o) == DsiStatus::Ok && b.m.r.peek(kMipiClockCtl) == 0);

  // Command mode: maximum return packet 32, Tear On, Display On; no DPI command, no port enable.
  Bench c(Platform::Broxton);
  BxtDsiOutput k = output();
  k.config.command_mode = true;
  CHECK(c.dsi.enable(k) == DsiStatus::Ok);
  CHECK(c.m.r.peek(MipiMaxReturnPktSize(0)) == 32 && c.before(seq(MipiSequence::TearOn), seq(MipiSequence::DisplayOn)));
  CHECK(!c.m.event("dpi0=66") && !(c.m.r.peek(BxtMipiPortCtrl(0)) & kDpiEnable.mask()));
  c.m.events.clear();
  CHECK(c.dsi.disable(k) == DsiStatus::Ok && c.before(seq(MipiSequence::TearOff), seq(MipiSequence::DisplayOff)) && !c.m.event("dpi0=65"));
}

void test_enable_geminilake() {
  using namespace bxtdsi;
  // Cold: DEVICE_READY clear, so the ports are prepared before device ready; no regulator; the TXESC dividers; GLK shadows.
  Bench b(Platform::GeminiLake);
  const BxtDsiOutput o = output();
  CHECK(b.dsi.enable(o) == DsiStatus::Ok && b.dsi.last_cold_boot());
  CHECK(b.m.r.peek(kTxescClkDiv1) == 0x20 && b.m.r.peek(kTxescClkDiv2) == 0x8 && b.m.r.writes_to(kMipiClockCtl).empty());
  CHECK(b.m.r.writes_to(kBxtPDsiRegulatorCfg).empty() && b.m.r.writes_to(kGtDispPwron).empty());
  CHECK(b.before(seq(MipiSequence::DeassertReset), "prepare0") && b.before("prepare0", "ready0=1"));
  CHECK(b.m.r.peek(MipiTlpxTimeCount(0)) == 6 && b.m.r.peek(MipiClkLaneTiming(0)) == b.m.r.peek(MipiDphyParam(0)));
  CHECK((b.m.r.peek(MipiCtrl(0)) & (kGlkMipiioEnable.mask() | kGlkMipiioResetReleased.mask())) ==
        (kGlkMipiioEnable.mask() | kGlkMipiioResetReleased.mask()));
  CHECK(b.m.r.peek(BxtMipiPortCtrl(0)) & kDpiEnable.mask());
  b.m.events.clear();
  CHECK(b.dsi.disable(o) == DsiStatus::Ok);
  CHECK(!(b.m.r.peek(MipiCtrl(0)) & (kGlkMipiioEnable.mask() | kGlkMipiioResetReleased.mask())));
  CHECK(!b.m.event("ready0=0"));   // Gemini Lake does not unprepare
  CHECK(b.before(seq(MipiSequence::DisplayOff), "ready0=5") && b.before("ready0=5", "pll-off"));

  // Warm: the firmware left the port ready: ULPS enter, exit, normal, then prepare.
  Bench w(Platform::GeminiLake);
  w.m.r.poke(MipiDeviceReady(0), 1);
  CHECK(w.dsi.enable(o) == DsiStatus::Ok && !w.dsi.last_cold_boot());
  CHECK(w.before("ready0=5", "ready0=3") && w.before("ready0=3", "ready0=1") && w.before("ready0=1", "prepare0"));
  CHECK(!(w.m.r.peek(MipiCtrl(0)) & kGlkLpWake.mask()));

  // Failures: the IO never powers; the AFE latch never comes.
  Bench d(Platform::GeminiLake);
  d.m.io_dead = true;
  CHECK(d.dsi.enable(o) == DsiStatus::PortNotReady && !d.dsi.enabled());
  CHECK(d.m.event(seq(MipiSequence::PowerOff)) && !(d.m.r.peek(kDsiPllEnable) & kPllDoEnable) && !(d.m.r.peek(MipiCtrl(0)) & kGlkMipiioEnable.mask()));
  Bench a(Platform::GeminiLake);
  a.m.afe_never = true;
  CHECK(a.dsi.enable(o) == DsiStatus::PortNotReady && a.m.event(seq(MipiSequence::PowerOff)));
}

void test_failures() {
  using namespace bxtdsi;
  const BxtDsiOutput o = output();
  {
    Bench b(Platform::Broxton);
    b.m.pll_stuck = true;
    CHECK(b.dsi.enable(o) == DsiStatus::PllNotLocked && !b.dsi.enabled());
    CHECK(!(b.m.r.peek(kDsiPllEnable) & kPllDoEnable) && !b.m.event(seq(MipiSequence::PowerOn)));
  }
  {
    // A PLL the firmware left locked is switched off before it is programmed.
    Bench b(Platform::Broxton);
    b.m.r.poke(kDsiPllEnable, kPllDoEnable | kPllLocked);
    CHECK(b.dsi.enable(o) == DsiStatus::Ok && b.before("pll-off", "pll-ctl") && b.before("pll-ctl", "pll-on"));
  }
  {
    Bench b(Platform::Broxton);
    b.m.dpi_silent = true;
    CHECK(b.dsi.enable(o) == DsiStatus::FifoTimeout && !b.dsi.enabled());
    CHECK(b.m.event(seq(MipiSequence::PowerOff)) && b.m.r.peek(MipiDeviceReady(0)) == 0 && !(b.m.r.peek(kGtDispPwron) & 4u));
    CHECK(!b.m.event(seq(MipiSequence::DisplayOn)));
  }
  {
    Bench b(Platform::Broxton);
    b.panel.fail = "bl+";
    CHECK(b.dsi.enable(o) == DsiStatus::HookFailed && !(b.m.r.peek(BxtMipiPortCtrl(0)) & kDpiEnable.mask()));
    CHECK(b.m.event(seq(MipiSequence::PowerOff)) && !b.m.event(seq(MipiSequence::BacklightOn)));
  }
  {
    Bench b(Platform::Broxton);
    b.panel.fail = seq(MipiSequence::BacklightOn);
    CHECK(b.dsi.enable(o) == DsiStatus::SequenceFailed && b.m.event("bl-") && b.m.event(seq(MipiSequence::PowerOff)));
  }
  {
    Bench b(Platform::Broxton);
    b.panel.fail = seq(MipiSequence::PowerOn);
    CHECK(b.dsi.enable(o) == DsiStatus::SequenceFailed && b.m.event(seq(MipiSequence::PowerOff)) && !(b.m.r.peek(kDsiPllEnable) & kPllDoEnable));
  }
  {
    // The Init OTP packet finds its FIFO full.
    Bench b(Platform::Broxton);
    b.m.fifo_full = true;
    CHECK(b.dsi.enable(o) == DsiStatus::FifoTimeout && !b.m.event(seq(MipiSequence::DisplayOn)));
  }
  {
    // Not on this platform; dual link without both ports.
    Bench b(Platform::IceLake);
    CHECK(b.dsi.enable(o) == DsiStatus::NotSupported && b.m.events.empty());
    Bench c(Platform::Broxton);
    BxtDsiOutput bad = o;
    bad.ports = 3;
    CHECK(c.dsi.enable(bad) == DsiStatus::BadConfig && c.m.events.empty());
  }
  {
    // Disable with a clock lane that never reaches LP-00 and FIFOs that never drain: every step still runs.
    Bench b(Platform::Broxton);
    CHECK(b.dsi.enable(o) == DsiStatus::Ok);
    b.m.afe_stuck_on = true;
    b.m.drain_stuck = true;
    b.m.events.clear();
    CHECK(b.dsi.disable(o) == DsiStatus::FifoTimeout && !b.dsi.enabled());
    CHECK(b.m.event("pll-off") && b.m.event(seq(MipiSequence::PowerOff)) && !(b.m.r.peek(BxtMipiPortCtrl(0)) & kDpiEnable.mask()));
  }
  {
    Bench b(Platform::Broxton);
    CHECK(b.dsi.enable(o) == DsiStatus::Ok);
    b.m.afe_stuck_on = true;
    CHECK(b.dsi.disable(o) == DsiStatus::PortNotReady && b.m.event(seq(MipiSequence::PowerOff)));
  }
}

}  // namespace

int main() {
  test_registers();
  test_rates_and_pll();
  test_escape_clocks();
  test_port_values();
  test_host();
  test_enable_broxton_video();
  test_enable_dual_and_command();
  test_enable_geminilake();
  test_failures();
  if (g_failed) {
    printf("IntelDisplaySklBxtDsiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklBxtDsiTest: passed\n");
  return 0;
}
