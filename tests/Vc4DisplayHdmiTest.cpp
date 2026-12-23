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

// The HDMI encoder of Vc4Display against FakeVc4DisplayHdmi (a model of the controller's register blocks and of the DDC bus) and FakeResourceControl:
// the placement access (D1); the mode arithmetic and checks (D3); the PHY of BCM2711 HDMI0/HDMI1 and BCM2712 as exact write sequences (D4); runtime
// resume and suspend with the reset of each family and their failures (D2); timings (D5); CSC (D6); post-enable, post-disable and power-down (D7);
// infoframes through the packet RAM (D8); scrambling over SCDC (D9); detection and EDID (D10); the firmware handover's take_over. Expected register
// values are worked out by hand from Vc4Display.md (section 12.7, 12.8) and CTA-861, not from the code.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "FakeVc4DisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace drivertest;
using R = HdmiRegister;
using Kind = driver::PlatformReferenceKind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const DisplayMode k1080p{148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, false, false};
const DisplayMode k4k60{594000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250, false, false};
const DisplayMode k4096p60{594000, 4096, 4184, 4272, 4400, 2160, 2168, 2178, 2250, false, false};
const DisplayMode k1440p60{241500, 2560, 2608, 2640, 2720, 1440, 1443, 1448, 1481, false, false, true, false};
const DisplayMode k480i{13500, 720, 739, 801, 858, 480, 488, 494, 525, true, true, true, true};

std::vector<uint8_t> make_edid(bool hdmi_vsdb, bool forum, uint8_t forum_rate = 120) {
  std::vector<uint8_t> e(256, 0);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[18] = 1, e[19] = 3;
  e[126] = 1;
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0 - sum);
  uint8_t* x = &e[128];
  x[0] = 0x02, x[1] = 3, x[3] = 0;
  uint32_t at = 4;
  if (hdmi_vsdb) {
    const uint8_t vsdb[8] = {(3 << 5) | 7, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x00, 60};   // Max_TMDS_Clock 300 MHz
    for (uint8_t b : vsdb) x[at++] = b;
  }
  if (forum) {
    const uint8_t hf[8] = {(3 << 5) | 7, 0xd8, 0x5d, 0xc4, 1, forum_rate, 0x80, 0};   // SCDC_Present
    for (uint8_t b : hf) x[at++] = b;
  }
  x[2] = static_cast<uint8_t>(at);
  sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + x[i]);
  x[127] = static_cast<uint8_t>(0 - sum);
  return e;
}

struct Rig {
  EventLog log;
  DmaArena arena{1 << 20};
  FakeVc4DisplayHdmi hw;
  FakeResourceControl resources{log};
  FakeVc4DisplayDdc ddc{&log};
  FakeDriverTime time{&log};
  driver::PlatformDevice device;
  HdmiConfig config;
  HdmiEncoder encoder;

  static driver::PlatformDevice make_device(HdmiVariant v) {
    const bool bcm2835 = v == HdmiVariant::Bcm2835;
    driver::PlatformDevice d = FakePlatformBus::make(bcm2835 ? "hdmi@7e902000" : "hdmi@7ef00700", bcm2835 ? "brcm,bcm2835-hdmi" : "brcm,bcm2711-hdmi0");
    if (bcm2835) {
      FakePlatformBus::add_reference(d, Kind::Clock, "pixel", 1);
      FakePlatformBus::add_reference(d, Kind::Clock, "hdmi", 1);
    } else {
      for (const char* c : {"hdmi", "bvb", "audio", "cec"}) FakePlatformBus::add_reference(d, Kind::Clock, c, 1);
      FakePlatformBus::add_reference(d, Kind::Reset, "", 2);
    }
    return d;
  }
  static HdmiConfig make_config(HdmiVariant v, uint64_t core) {
    HdmiConfig c;
    c.port = (v == HdmiVariant::Bcm2711Hdmi1 || v == HdmiVariant::Bcm2712Hdmi1) ? 1 : 0;
    c.max_tmds_hz = v == HdmiVariant::Bcm2835 ? 162'000'000 : (v == HdmiVariant::Bcm2711Hdmi1 ? 340'000'000 : 600'000'000);
    c.firmware_max_core_hz = core;
    return c;
  }
  Rig(HdmiVariant v, uint64_t core = 600'000'000, bool with_ddc = true, IHotplugLine* hpd = nullptr)
      : hw(v, &log), device(make_device(v)), config(make_config(v, core)),
        encoder(arena, hw.regs, &resources, device, time, config, with_ddc ? &ddc : nullptr, hpd) {
    resources.set_rate(device, "hdmi", 216'000'000);   // the firmware's HSM rate
    if (v != HdmiVariant::Bcm2835) resources.set_rate(device, "cec", 27'000'000);
  }
  std::string res(const char* call, const char* name) { return std::string(call) + " " + device.name.view().data() + " " + name; }
  int clocks(const char* name) { return resources.enable_count(device, name); }
};

// --- D1

void placement() {
  for (HdmiVariant v : {HdmiVariant::Bcm2835, HdmiVariant::Bcm2711Hdmi0, HdmiVariant::Bcm2711Hdmi1, HdmiVariant::Bcm2712Hdmi0, HdmiVariant::Bcm2712Hdmi1}) {
    FakeVc4DisplayHdmi hw(v);
    CHECK(hw.regs.complete());
  }
  CHECK(hdmi_blocks_used(HdmiVariant::Bcm2835) == ((1u << uint32_t(HdmiBlock::Hdmi)) | (1u << uint32_t(HdmiBlock::Hd))));
  CHECK(*hdmi_variant(Chip::Bcm2711, 1) == HdmiVariant::Bcm2711Hdmi1 && *hdmi_variant(Chip::Bcm2837, 0) == HdmiVariant::Bcm2835);
  CHECK(!hdmi_variant(Chip::Bcm2835, 1) && !hdmi_variant(Chip::Cygnus, 0) && *hdmi_variant(Chip::Bcm2712D0, 1) == HdmiVariant::Bcm2712Hdmi1);
  CHECK(hdmi_block_name(HdmiBlock::Ram).equals("packet"));
  {
    // A missing block or a window too small for the variant's registers is not complete.
    HdmiRegs regs(HdmiVariant::Bcm2711Hdmi0);
    RegisterModel small("phy", 0x40);
    FakeVc4DisplayHdmi hw(HdmiVariant::Bcm2711Hdmi0);
    for (uint32_t b = 1; b < reg::kHdmiBlockCount; ++b)
      if (hw.has_block(HdmiBlock(b))) regs.attach(HdmiBlock(b), hw.block(HdmiBlock(b)));
    CHECK(regs.complete());
    regs.attach(HdmiBlock::Phy, small);   // TX_PHY_CHANNEL_SWAP at 0x4c lies outside
    CHECK(!regs.complete());
    HdmiRegs empty(HdmiVariant::Bcm2835);
    CHECK(!empty.complete());
    CHECK(empty.read(R::VidCtl) == 0 && empty.bad_accesses() == 1);
  }
  {
    FakeVc4DisplayHdmi hw(HdmiVariant::Bcm2711Hdmi0);
    // HDMI_M_CTL exists only on BCM2835: nothing happens, and the access is counted.
    CHECK(!hw.regs.has(R::MCtl) && hw.regs.read(R::MCtl) == 0 && hw.regs.bad_accesses() == 1);
    hw.regs.write(R::MCtl, 1);
    CHECK(hw.regs.bad_accesses() == 2);
    hw.regs.write(R::VidCtl, 0x1234);
    CHECK(hw.block(HdmiBlock::Hd).peek(0x44) == 0x1234);   // hd + 0x44 on BCM2711 HDMI0
    CHECK(*hw.regs.offset_of(R::MaiData) == 0x1c && !hw.regs.offset_of(R::MCtl));
    // The packet RAM after its start: inside the 0x200 window, not past it; no unaligned offsets.
    CHECK(hw.regs.write_after(R::RamPacketStart, 0x1fc, 7) && hw.block(HdmiBlock::Ram).peek(0x1fc) == 7);
    CHECK(!hw.regs.write_after(R::RamPacketStart, 0x200, 7) && !hw.regs.write_after(R::RamPacketStart, 2, 7));
    CHECK(hw.clean());
  }
}

// --- D3

void mode_math() {
  HdmiOutput rgb8;
  HdmiOutput rgb12 = rgb8;
  rgb12.bpc = 12;
  HdmiOutput yuv422 = rgb12;
  yuv422.format = HdmiFormat::Yuv422;
  CHECK(hdmi_tmds_rate(k1080p, rgb8) == 148'500'000 && hdmi_tmds_rate(k1080p, rgb12) == 222'750'000 && hdmi_tmds_rate(k1080p, yuv422) == 148'500'000);
  CHECK(hdmi_tmds_rate(k480i, rgb8) == 27'000'000);   // double clocked
  CHECK(hdmi_hsm_rate(148'500'000) == 149'985'000 && hdmi_hsm_rate(25'175'000) == 120'000'000);
  CHECK(hdmi_bvb_rate(148'500'000) == 75'000'000 && hdmi_bvb_rate(148'500'001) == 150'000'000 && hdmi_bvb_rate(297'000'000) == 150'000'000 &&
        hdmi_bvb_rate(594'000'000) == 300'000'000);
  CHECK(mode_refresh_hz(k1080p) == 60 && mode_refresh_hz(k480i) == 60 && mode_refresh_hz(k4k60) == 60);

  HdmiLimits l2711;
  l2711.max_tmds_hz = 600'000'000;
  l2711.firmware_max_core_hz = 600'000'000;
  l2711.sink_scrambling = true;
  DisplayMode m = k1080p;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l2711, rgb8, m) == HdmiModeStatus::Ok);
  // BCM2835: 162 MHz, RGB 8 bpc only.
  HdmiLimits l2835;
  l2835.max_tmds_hz = 162'000'000;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2835, l2835, rgb8, m) == HdmiModeStatus::Ok);
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2835, l2835, rgb12, m) == HdmiModeStatus::BadFormat);
  HdmiOutput yuv8 = rgb8;
  yuv8.format = HdmiFormat::Yuv444;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2835, l2835, yuv8, m) == HdmiModeStatus::BadFormat);
  DisplayMode fast = k1080p;
  fast.clock_khz = 165'000;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2835, l2835, rgb8, fast) == HdmiModeStatus::ClockTooHigh && fast.clock_khz == 165'000);
  HdmiOutput rgb9 = rgb8;
  rgb9.bpc = 9;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l2711, rgb9, m) == HdmiModeStatus::BadFormat);
  // 4K60 (594 MHz): needs the 550 MHz core and a sink that scrambles; 4096 wide at 60 Hz needs 600 MHz.
  m = k4k60;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l2711, rgb8, m) == HdmiModeStatus::Ok);
  HdmiLimits l = l2711;
  l.firmware_max_core_hz = 500'000'000;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l, rgb8, m) == HdmiModeStatus::NeedsCoreClock);
  l = l2711;
  l.sink_scrambling = false;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l, rgb8, m) == HdmiModeStatus::NeedsScrambling);
  l = l2711;
  l.sink_max_tmds_hz = 300'000'000;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l, rgb8, m) == HdmiModeStatus::ClockTooHigh);
  l = l2711;
  l.max_tmds_hz = 340'000'000;   // HDMI1
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi1, l, rgb8, m) == HdmiModeStatus::ClockTooHigh);
  m = k4096p60;
  l = l2711;
  l.firmware_max_core_hz = 550'000'000;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2712Hdmi0, l, rgb8, m) == HdmiModeStatus::NeedsCoreClock);
  l.firmware_max_core_hz = 600'000'000;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2712Hdmi0, l, rgb8, m) == HdmiModeStatus::Ok);
  // Wi-Fi coexistence: 241.5 MHz (2.415 GHz bit rate) moves to 238.56 MHz; only with the property.
  m = k1440p60;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l2711, rgb8, m) == HdmiModeStatus::Ok && m.clock_khz == 241'500);
  l = l2711;
  l.wifi_coexistence = true;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l, rgb8, m) == HdmiModeStatus::Ok && m.clock_khz == kWifiAvoidClockKhz);
  m.clock_khz = 242'300;   // 2.423 GHz: outside
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l, rgb8, m) == HdmiModeStatus::Ok && m.clock_khz == 242'300);
  // BCM2711 odd timings: a double-clocked mode has its odd porch / sync shortened; the rest is refused. BCM2712 takes them.
  m = k480i;   // hsync_start - hdisplay = 19 (odd), hsync_end - hsync_start then 62
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l2711, rgb8, m) == HdmiModeStatus::Ok && m.hsync_start == 738 && m.hsync_end == 801 - 1);
  m = k1080p;
  m.hsync_start = 2009;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l2711, rgb8, m) == HdmiModeStatus::OddTiming && m.hsync_start == 2009);
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2712Hdmi0, l2711, rgb8, m) == HdmiModeStatus::Ok);
  m.htotal = 2201;
  m.hsync_start = 2008;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi1, l2711, rgb8, m) == HdmiModeStatus::OddTiming);
  m = k1080p;
  m.vsync_start = 1000;
  CHECK(hdmi_check_mode(HdmiVariant::Bcm2711Hdmi0, l2711, rgb8, m) == HdmiModeStatus::BadMode);

  // CSC choice.
  HdmiCsc c = hdmi_csc_for(rgb8);
  CHECK(c.rows == table::kHdmiCscRgbToRgb[0] && c.xbar == kXbarRgb && c.order[0] == 0 && c.order[2] == 2);
  HdmiOutput y = yuv8;
  y.limited_range = true;
  c = hdmi_csc_for(y);
  CHECK(c.rows == table::kHdmiCscRgbToYuvBt709[1] && c.order[0] == 1 && c.order[1] == 2 && c.order[2] == 0 && c.xbar == kXbarDefault);
  y.colorimetry = HdmiColorimetry::Bt601;
  CHECK(hdmi_csc_for(y).rows == table::kHdmiCscRgbToYuvBt601[1]);
  y.colorimetry = HdmiColorimetry::Bt2020;
  y.format = HdmiFormat::Yuv422;
  c = hdmi_csc_for(y);
  CHECK(c.rows == table::kHdmiCscRgbToYuvBt2020[1] && c.order[0] == 0);
}

void sink_caps() {
  std::vector<uint8_t> e = make_edid(true, true);
  HdmiSinkCaps caps = hdmi_sink_caps(ConstByteView(e.data(), e.size()));
  CHECK(caps.hdmi && caps.scdc && caps.max_tmds_hz == 600'000'000 && !caps.scrambling_below_340);
  e = make_edid(true, false);
  caps = hdmi_sink_caps(ConstByteView(e.data(), e.size()));
  CHECK(caps.hdmi && !caps.scdc && caps.max_tmds_hz == 300'000'000);
  e = make_edid(false, false);
  caps = hdmi_sink_caps(ConstByteView(e.data(), e.size()));
  CHECK(!caps.hdmi && !caps.scdc && caps.max_tmds_hz == 0);
  caps = hdmi_sink_caps(ConstByteView(e.data(), 128));   // no extension
  CHECK(!caps.hdmi);
  // Every truncation and every single-bit flip: no read outside the bytes (ASan), and a block whose checksum breaks is ignored.
  e = make_edid(true, true);
  for (size_t n = 0; n <= e.size(); ++n) (void)hdmi_sink_caps(ConstByteView(e.data(), n));
  uint32_t ignored = 0;
  for (size_t bit = 0; bit < e.size() * 8; ++bit) {
    std::vector<uint8_t> f = e;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const HdmiSinkCaps flipped = hdmi_sink_caps(ConstByteView(f.data(), f.size()));
    if (bit >= 128 * 8 && !flipped.hdmi && !flipped.scdc) ++ignored;
  }
  CHECK(ignored == 128 * 8);   // any flip in the extension breaks its checksum: the block is skipped
  // A data block claiming more bytes than the collection has ends the walk.
  e = make_edid(true, true);
  e[128 + 4] = (3 << 5) | 31;
  uint8_t sum = 0;
  for (int i = 128; i < 255; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[255] = static_cast<uint8_t>(0 - sum);
  caps = hdmi_sink_caps(ConstByteView(e.data(), e.size()));
  CHECK(!caps.hdmi && !caps.scdc);
}

// --- D4

void phy_bcm2711() {
  CHECK(bcm2711_phy_vco(148'500'000)->divider == 3 && bcm2711_phy_vco(148'500'000)->vco_hz == 4'455'000'000);
  CHECK(bcm2711_phy_vco(594'000'000)->divider == 1 && bcm2711_phy_vco(25'200'000)->divider == 12);
  CHECK(!bcm2711_phy_vco(0));
  CHECK(phy_rm_offset(4'455'000'000) == 0xa500000 && phy_rm_offset(5'940'000'000) == 0xdc00000);
  CHECK(bcm2711_vco_gain(3'300'000'000) == 0xf && bcm2711_vco_gain(3'600'000'000) == 0xc && bcm2711_vco_gain(4'000'000'000) == 0x6 &&
        bcm2711_vco_gain(4'455'000'000) == 0x5 && bcm2711_vco_gain(5'000'000'000) == 0x7 && bcm2711_vco_gain(5'940'000'000) == 0x2);
  CHECK(bcm2711_icp(3'600'000'000) == 0x1c && bcm2711_icp(3'700'000'000) == 0x18);
  {
    FakeVc4DisplayHdmi hw(HdmiVariant::Bcm2711Hdmi0);
    HdmiPhy phy(hw.regs);
    CHECK(phy.init(148'500'000));
    CHECK(hw.block(HdmiBlock::Phy).wrote_exactly({
        {0x000, 0x0f}, {0x004, 0x400}, {0x004, 0x10}, {0x000, 0x0},   // 2, 3, 4
        {0x050, 0}, {0x054, 0},                                       // 6
        {0x028, 0x300},                                               // 8 VCO divider 3
        {0x05c, 0x0e14e147},                                          // 9
        {0x01c, 0x2060},                                              // 10 VCO_SEL 0 (4.455 GHz)
        {0x020, 0x8a7800},                                            // 11
        {0x034, 0x1},                                                 // 13
        {0x044, 0},                                                   // 14
        {0x014, 0x865d8},                                             // 15 ICP 0x18
        {0x008, 0x0909090c}, {0x00c, 0x94a58}, {0x010, 0x50003},      // 16 (75..165 MHz row)
        {0x04c, 0x3210},                                              // 17 identity
        {0x000, 0x0}, {0x000, 0x30},                                  // 18
    }));
    CHECK(hw.block(HdmiBlock::Rm).wrote_exactly({{0x000, 0xa0010}, {0x018, 0x8a500000}, {0x01c, 0x2000000}}));
    hw.clear_logs();
    phy.disable();
    CHECK(hw.block(HdmiBlock::Phy).wrote_exactly({{0x000, 0x0f}, {0x004, 0x400}}));
    phy.rng_enable();
    CHECK(hw.block(HdmiBlock::Phy).peek(0x004) == 0x400);
    phy.rng_disable();
    CHECK(hw.block(HdmiBlock::Phy).peek(0x004) == 0x410);
    CHECK(hw.clean() && hw.regs.bad_accesses() == 0);
  }
  {
    // HDMI1: lanes swapped (1, 0, CK, 2): logical lane 2 takes the clock lane's settings and the clock field a data lane's.
    FakeVc4DisplayHdmi hw(HdmiVariant::Bcm2711Hdmi1);
    HdmiPhy phy(hw.regs);
    CHECK(phy.init(148'500'000));
    CHECK(hw.block(HdmiBlock::Phy).peek(0x008) == 0x0c090909 && hw.block(HdmiBlock::Phy).peek(0x00c) == 0xc4a52 &&
          hw.block(HdmiBlock::Phy).peek(0x010) == 0x53000 && hw.block(HdmiBlock::Phy).peek(0x04c) == 0x2301);
    // 594 MHz: divider 1, VCO_SEL (5.94 GHz > 4.5), TMDS word select 3, the 450..600 MHz row.
    hw.clear_logs();
    CHECK(phy.init(594'000'000));
    CHECK((hw.block(HdmiBlock::Phy).peek(0x01c) & (1u << 9)) && hw.block(HdmiBlock::Phy).peek(0x044) == 3 &&
          (hw.block(HdmiBlock::Phy).peek(0x010) >> 16) == 0x2 && (hw.block(HdmiBlock::Phy).peek(0x028) >> 8 & 0xff) == 1);
    CHECK(hw.block(HdmiBlock::Rm).peek(0x018) == (0x80000000u | 0xdc00000u));
    CHECK(hw.clean() && hw.regs.bad_accesses() == 0);
  }
}

void phy_bcm2712() {
  const Optional<PhyVco> v = bcm2712_phy_vco(148'500'000);
  CHECK(v && v->divider == 7 && v->vco_hz == 10'395'000'000);   // dividers 6..8 keep 8..12 GHz
  CHECK(bcm2712_phy_vco(594'000'000)->divider == 2);            // min 2 (11.88 GHz), max 2
  CHECK(!bcm2712_phy_vco(1'300'000'000) && !bcm2712_phy_vco(0));
  FakeVc4DisplayHdmi hw(HdmiVariant::Bcm2712Hdmi0);
  HdmiPhy phy(hw.regs);
  CHECK(phy.init(148'500'000));
  CHECK(hw.block(HdmiBlock::Phy).wrote_exactly({
      {0x000, 0}, {0x004, 0},                                                                      // 2
      {0x060, 0x810c6000}, {0x064, 0x00b8c451}, {0x068, 0x46402e31}, {0x06c, 0x00b8c005}, {0x070, 0x42410261},
      {0x074, 0xcc021001}, {0x078, 0xc8301c80}, {0x07c, 0xb0804444}, {0x080, 0xf80f8000},          // 3
      {0x01c, (1u << 13) | 54},                                                                    // 4
      {0x000, 0x7f},                                                                               // 5
      {0x02c, (1u << 10) | 7},                                                                     // 7
      {0x044, 0},                                                                                  // 8
      {0x028, (2u << 2) | 1},                                                                      // 9
      {0x008, 0x80828700}, {0x00c, 0x80828700}, {0x010, 0x80828700}, {0x014, 0x80828700},          // 10 (up to 222 MHz)
      {0x054, 0},                                                                                  // 11
      {0x004, 0x1cf},                                                                              // 12
      {0x194, 1},                                                                                  // 13
      {0x190, 0}, {0x190, 1},                                                                      // 14
  }));
  CHECK(hw.block(HdmiBlock::Rm).wrote_exactly({{0x018, 0x80000000u | 0x18100000u}}));
  hw.clear_logs();
  phy.disable();
  phy.rng_enable();   // no RNG on BCM2712: nothing
  CHECK(hw.block(HdmiBlock::Phy).wrote_exactly({{0x000, 0}, {0x004, 0}}));
  CHECK(!phy.init(1'300'000'000));
  CHECK(hw.clean() && hw.regs.bad_accesses() == 0);
}

void phy_bcm2835() {
  FakeVc4DisplayHdmi hw(HdmiVariant::Bcm2835);
  HdmiPhy phy(hw.regs);
  CHECK(phy.init(148'500'000));
  CHECK(hw.writes_to(R::TxPhyResetCtl) == std::vector<uint64_t>({0xf0000, 0}));
  phy.rng_enable();
  CHECK((hw.peek(R::TxPhyCtl0) & (1u << 25)) == 0);
  phy.rng_disable();
  CHECK(hw.peek(R::TxPhyCtl0) & (1u << 25));
  phy.disable();
  CHECK(hw.peek(R::TxPhyResetCtl) == 0xf0000 && hw.regs.bad_accesses() == 0);
}

// --- D2, D5, D6, D7, D8 on BCM2711 HDMI0

void enable_bcm2711() {
  Rig rig(HdmiVariant::Bcm2711Hdmi0);
  HdmiEncoder& e = rig.encoder;
  CHECK(e.kind() == Encoder::Hdmi0);
  CHECK(e.pre_configure(k1080p));
  CHECK(e.runtime_references() == 1);
  CHECK(rig.log.in_order({
      rig.res("clock_enable", "hdmi"), rig.res("clock_enable", "audio"),        // runtime resume
      rig.res("reset_assert", ""), rig.res("reset_release", ""),                // reset: the line,
      "hd w 0x0 0x0",                                                           //   DVP_CTL = 0,
      "dvp w 0xbc 0x2",                                                         //   CLOCK_STOP.PIXEL
      "cec w 0x10 0xf000",                                                      // CEC address 15,
      "cec w 0x10 0xf2a3",                                                      // divider 27 MHz / 40 kHz = 675
      "hdmi w 0xbc 0x10000",                                                    // RAM_PACKET_ENABLE
      rig.res("clock_set_rate", "hdmi") + " 149985000",                         // HSM 1.01 x TMDS
      rig.res("clock_set_rate", "bvb") + " 75000000", rig.res("clock_enable", "bvb"),
      "cec w 0x10 0xf2a3",                                                      // the divider again (the cec clock did not move)
      "phy w 0x0 0xf",                                                          // PHY init
      "phy w 0x0 0x30",
      "hdmi w 0xe0 0x8020",                                                     // MANUAL_FORMAT, IGNORE_VSYNC_PREDICTS
      "hdmi w 0xe4 0x58c780",                                                   // HORZA: HFP 88, VPOS, HPOS, HAP 1920
      "hdmi w 0xe8 0x94002c",                                                   // HORZB: HBP 148, HSP 44
      "hdmi w 0xec 0x5040438", "hdmi w 0xf4 0x5040438",                        // VERTA0/1: VSP 5, VFP 4, VAL 1080
      "hdmi w 0xf0 0x24", "hdmi w 0xf8 0x44c0024",                              // VERTB0 VBP 36; VERTB1 VSPO 1100
      "dvp w 0xbc 0x0",                                                         // CLOCK_STOP = 0
  }));
  CHECK((rig.hw.peek(R::SchedulerControl) & ((1u << 15) | (1u << 5))) == ((1u << 15) | (1u << 5)));
  CHECK(rig.hw.peek(R::DeepColorConfig1) == (2u << 8) && rig.hw.peek(R::GcpWord1) == 0x10 && (rig.hw.peek(R::GcpConfig) >> 31) == 1);
  // A 600 MHz port is assumed to scramble from bind (the firmware may have left it so) until its first disable; a 148.5 MHz mode starts no check.
  CHECK(e.scrambling_enabled() && !e.scrambling_check_pending() && !rig.log.contains("scdc w 0x20 0x3"));
  // pre_enable: the identity RGB CSC, the four registers in order, FIFO master.
  rig.log.clear();
  CHECK(e.pre_enable(k1080p));
  CHECK(rig.hw.peek(R::Csc1211) == 0x2000 && rig.hw.peek(R::Csc2221) == 0x20000000 && rig.hw.peek(R::Csc3433) == 0x2000);
  CHECK(rig.hw.peek(R::VecInterfaceCfg) == 0 && rig.hw.peek(R::VecInterfaceXbar) == 0x354021 && rig.hw.peek(R::CscChannelCtl) == 0 &&
        rig.hw.peek(R::CscCtl) == 0x7);
  CHECK(rig.hw.peek(R::FifoCtl) == 1);
  // post_enable: video on, HDMI mode, AVI (slot 2) and SPD (slot 3), FIFO recentre.
  rig.log.clear();
  CHECK(e.post_enable(k1080p));
  CHECK(e.running());
  const uint32_t vid = static_cast<uint32_t>(rig.hw.peek(R::VidCtl));
  CHECK(vid == 0xe0810000u);   // ENABLE, UNDERFLOW_ENABLE, FRAME_COUNTER_RESET, CLRRGB, BLANK_INSERT_EN
  CHECK((vid & ((1u << 28) | (1u << 27) | (1u << 18))) == 0);   // positive syncs, BLANKPIX cleared
  CHECK(rig.hw.peek(R::SchedulerControl) & 1);
  CHECK(rig.hw.slot(2) == std::vector<uint32_t>({0x000d0282, 0x00281027, 0x10, 0, 0, 0, 0, 0, 0}));   // AVI, VIC 16, 16:9
  const std::vector<uint32_t> spd = rig.hw.slot(3);
  CHECK((spd[0] & 0xffffff) == 0x190183);   // SPD type 0x83, version 1, length 25
  CHECK((rig.hw.peek(R::RamPacketConfig) & 0x1000c) == 0x1000c);
  CHECK(rig.log.in_order({"hdmi w 0xe0 0x8021", "packet w 0x48 0xd0282", "hdmi w 0xbc 0x10004", "packet w 0x6c 0x190183", "hdmi w 0xbc 0x1000c",
                          "hdmi w 0x74 0x1", "hdmi w 0x74 0x41", "delay 1000", "hdmi w 0x74 0x1", "hdmi w 0x74 0x41"}));
  CHECK(rig.hw.writes_to(R::FifoCtl) == std::vector<uint64_t>({1, 1, 0x41, 1, 0x41}));   // pre_enable, then the recentre
  CHECK(rig.hw.clean() && rig.hw.regs.bad_accesses() == 0);

  // post_disable and power_down: packets stopped, video cleared, PHY reset, scrambling cleared (assumed on at bind for a 600 MHz port), clocks off.
  rig.log.clear();
  e.post_disable();
  CHECK(rig.hw.peek(R::RamPacketConfig) == 0x10000 && !(rig.hw.peek(R::VidCtl) & (1u << 31)) && (rig.hw.peek(R::VidCtl) & (1u << 23)));
  CHECK(rig.log.in_order({"hdmi w 0xbc 0x10000", "hd w 0x44 0xe0810000", "delay 1000", "hd w 0x44 0x60810000"}));
  e.power_down();
  CHECK(rig.hw.peek(R::VidCtl) & (1u << 18));
  CHECK(rig.hw.peek(R::TxPhyResetCtl) == 0x0f && rig.hw.peek(R::RamPacketConfig) == 0);
  CHECK(rig.log.in_order({"phy w 0x0 0xf", "hdmi w 0x1c4 0x0", "scdc w 0x20 0x0", rig.res("clock_disable", "bvb"), "hdmi w 0xbc 0x0",
                          rig.res("clock_disable", "audio"), rig.res("clock_disable", "hdmi")}));
  CHECK(!e.scrambling_enabled() && e.runtime_references() == 0 && rig.resources.all_off() && rig.resources.unbalanced == 0);
  CHECK(rig.hw.clean() && rig.hw.regs.bad_accesses() == 0);
}

void csc_variants() {
  {
    // BCM2712, YUV 4:2:2 limited BT.709: rows in order 0, 1, 2; the 4:2:2 bits.
    Rig rig(HdmiVariant::Bcm2712Hdmi0);
    HdmiOutput o;
    o.format = HdmiFormat::Yuv422;
    o.limited_range = true;
    o.bpc = 12;
    rig.encoder.set_output(o);
    CHECK(rig.encoder.pre_enable(k1080p));
    const auto& m = table::kHdmiCscRgbToYuvBt709[1];
    CHECK(rig.hw.peek(R::Csc1211) == (uint32_t{m[0][1]} << 16 | m[0][0]) && rig.hw.peek(R::Csc3433) == (uint32_t{m[2][3]} << 16 | m[2][2]));
    CHECK(rig.hw.peek(R::VecInterfaceCfg) == 0x8 && rig.hw.peek(R::VecInterfaceXbar) == 0x543210 && rig.hw.peek(R::CscChannelCtl) == 0x80 &&
          rig.hw.peek(R::CscCtl) == 0x7f);
    // Back to RGB: the 4:2:2 registers are written as zero again.
    o = HdmiOutput{};
    rig.encoder.set_output(o);
    CHECK(rig.encoder.pre_enable(k1080p));
    CHECK(rig.hw.peek(R::VecInterfaceCfg) == 0 && rig.hw.peek(R::CscChannelCtl) == 0 && rig.hw.peek(R::CscCtl) == 0x7);
  }
  {
    // YUV 4:4:4 full BT.601: matrix rows 1, 2, 0 into register rows 1, 2, 3.
    Rig rig(HdmiVariant::Bcm2711Hdmi1);
    HdmiOutput o;
    o.format = HdmiFormat::Yuv444;
    o.colorimetry = HdmiColorimetry::Bt601;
    rig.encoder.set_output(o);
    CHECK(rig.encoder.pre_enable(k1080p));
    const auto& m = table::kHdmiCscRgbToYuvBt601[0];
    CHECK(rig.hw.peek(R::Csc1211) == (uint32_t{m[1][1]} << 16 | m[1][0]) && rig.hw.peek(R::Csc2221) == (uint32_t{m[2][1]} << 16 | m[2][0]) &&
          rig.hw.peek(R::Csc3231) == (uint32_t{m[0][1]} << 16 | m[0][0]) && rig.hw.peek(R::Csc3433) == (uint32_t{m[0][3]} << 16 | m[0][2]));
    CHECK(rig.hw.regs.bad_accesses() == 0);
  }
  {
    // BCM2835: limited RGB through the custom matrix, full range with the CSC off; ORDER BGR either way.
    Rig rig(HdmiVariant::Bcm2835);
    HdmiOutput o;
    o.limited_range = true;
    rig.encoder.set_output(o);
    CHECK(rig.encoder.pre_enable(k1080p));
    CHECK(rig.hw.peek(R::Csc1211) == 0 && rig.hw.peek(R::Csc1413) == 0x010006e0 && rig.hw.peek(R::Csc2221) == 0x06e00000 &&
          rig.hw.peek(R::Csc2423) == 0x01000000 && rig.hw.peek(R::Csc3231) == 0x6e0 && rig.hw.peek(R::Csc3433) == 0x01000000);
    CHECK(rig.hw.peek(R::CscCtl) == ((1u << 5) | (3u << 2) | 2 | 1));
    rig.encoder.set_output(HdmiOutput{});
    CHECK(rig.encoder.pre_enable(k1080p));
    CHECK(rig.hw.peek(R::CscCtl) == (1u << 5));
    CHECK(rig.hw.regs.bad_accesses() == 0);
  }
}

void bcm2835_flow() {
  Rig rig(HdmiVariant::Bcm2835);
  HdmiEncoder& e = rig.encoder;
  CHECK(e.pre_configure(k480i));   // 27 MHz TMDS, pixel repetition, negative syncs
  CHECK(rig.log.in_order({rig.res("clock_enable", "hdmi"), "delay 1", "hdmi w 0xa0 0x10000", rig.res("clock_set_rate", "hdmi") + " 120000000",
                          rig.res("clock_set_rate", "pixel") + " 27000000", rig.res("clock_enable", "pixel")}));
  CHECK(rig.hw.writes_to(R::MCtl) == std::vector<uint64_t>({4, 0, 1}) && rig.hw.writes_to(R::SwResetControl) == std::vector<uint64_t>({3, 0}));
  CHECK(rig.hw.peek(R::CecCpuMaskSet) == 0xffffffffu && rig.clocks("pixel") == 1 && rig.clocks("hdmi") == 1);
  CHECK(rig.resources.rate(rig.device, "pixel") == 27'000'000 && rig.resources.rate(rig.device, "hdmi") == 120'000'000);
  // The CEC divider follows the HSM: 120 MHz / 40 kHz = 3000.
  CHECK(reg::kVc4HdmiCecDivClkCnt.take(static_cast<uint32_t>(rig.hw.peek(R::CecCntrl1))) == 3000);
  // VC4 timings, doubled horizontally: HAP 1440, HFP 38, HSP 124, HBP 114; no VPOS/HPOS (negative); per-field vertical values.
  CHECK(rig.hw.peek(R::Horza) == 1440);
  CHECK(rig.hw.peek(R::Horzb) == ((114u << 20) | (124u << 10) | 38u));
  CHECK(rig.hw.peek(R::Verta0) == ((3u << 20) | (4u << 13) | 240u) && rig.hw.peek(R::Verta1) == rig.hw.peek(R::Verta0));
  CHECK(rig.hw.peek(R::Vertb0) == 15 && rig.hw.peek(R::Vertb1) == 16);
  CHECK((rig.hw.peek(R::MiscControl) & 0xf) == 1);
  CHECK(e.post_enable(k480i));
  CHECK((rig.hw.peek(R::VidCtl) & ((1u << 28) | (1u << 27))) == ((1u << 28) | (1u << 27)));   // VSYNC_LOW, HSYNC_LOW
  // The AVI frame for 480i: VIC 6 (720(1440)x480i, 4:3), pixel repetition 1.
  const std::vector<uint32_t> avi = rig.hw.slot(2);
  CHECK((avi[2] & 0xff) == 6 && ((avi[2] >> 8) & 0xf) == 1);
  e.post_disable();
  e.power_down();
  CHECK(rig.resources.all_off() && rig.resources.unbalanced == 0 && rig.hw.regs.bad_accesses() == 0);
  // The HSM stopped (no monitor at boot): never touch the registers.
  Rig dead(HdmiVariant::Bcm2835);
  dead.resources.set_rate(dead.device, "hdmi", 0);
  CHECK(!dead.encoder.pre_configure(k480i) && dead.encoder.last_status() == HdmiStatus::HsmStopped);
  CHECK(dead.hw.writes_to(R::MCtl).empty() && dead.resources.all_off());
}

void bcm2712_disable() {
  Rig rig(HdmiVariant::Bcm2712Hdmi1);
  CHECK(rig.encoder.kind() == Encoder::Hdmi1);
  CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p) && rig.encoder.post_enable(k1080p));
  rig.encoder.post_disable();
  // BCM2712 keeps ENABLE (clearing it locks the controller) and blanks instead.
  CHECK((rig.hw.peek(R::VidCtl) & (1u << 31)) && (rig.hw.peek(R::VidCtl) & (1u << 18)) && (rig.hw.peek(R::VidCtl) & (1u << 23)));
  rig.encoder.power_down();
  CHECK(rig.resources.all_off() && rig.hw.regs.bad_accesses() == 0 && rig.hw.clean());
}

void failures() {
  {
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.resources.fail("clock_set_rate", "bvb", driver::ResourceStatus::Failed);
    CHECK(!rig.encoder.pre_configure(k1080p) && rig.encoder.last_status() == HdmiStatus::ClockFailed);
    CHECK(rig.resources.all_off() && rig.encoder.runtime_references() == 0 && rig.hw.peek(R::RamPacketConfig) == 0);
  }
  {
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.resources.fail("clock_enable", "audio", driver::ResourceStatus::Timeout);
    CHECK(!rig.encoder.pre_configure(k1080p) && rig.encoder.last_status() == HdmiStatus::ClockFailed && rig.resources.all_off());
    rig.resources.fail("reset_assert", "", driver::ResourceStatus::Failed);
    CHECK(!rig.encoder.pre_configure(k1080p) && rig.resources.all_off());
  }
  {
    Rig rig(HdmiVariant::Bcm2835);
    rig.resources.fail("clock_enable", "pixel", driver::ResourceStatus::Failed);
    CHECK(!rig.encoder.pre_configure(k1080p) && rig.resources.all_off() && rig.resources.unbalanced == 0);
  }
  {
    // No resource control: nothing can be switched.
    EventLog log;
    DmaArena arena(1 << 20);
    FakeVc4DisplayHdmi hw(HdmiVariant::Bcm2711Hdmi0);
    FakeDriverTime time;
    driver::PlatformDevice d = Rig::make_device(HdmiVariant::Bcm2711Hdmi0);
    HdmiEncoder e(arena, hw.regs, nullptr, d, time, Rig::make_config(HdmiVariant::Bcm2711Hdmi0, 600'000'000));
    CHECK(!e.pre_configure(k1080p) && e.last_status() == HdmiStatus::NoResources);
    CHECK(!e.take_over() && e.runtime_get() == HdmiStatus::NoResources && e.detect() == HdmiConnection::Unknown);
    CHECK(hw.block(HdmiBlock::Hdmi).writes().empty());
  }
  {
    // A mode the port refuses never touches anything.
    Rig rig(HdmiVariant::Bcm2711Hdmi1);
    CHECK(!rig.encoder.pre_configure(k4k60) && rig.encoder.last_status() == HdmiStatus::BadMode && rig.log.size() == 0);
  }
  {
    // HDMI_ACTIVE never follows: post_enable fails after the full 1000 ms.
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.hw.active_follows = false;
    CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p));
    const uint64_t before = rig.time.total_delay_us();
    CHECK(!rig.encoder.post_enable(k1080p) && rig.encoder.last_status() == HdmiStatus::NotActive);
    CHECK(rig.time.total_delay_us() - before >= kHdmiActivePollUs);
    rig.encoder.post_disable();
    rig.encoder.power_down();
    CHECK(rig.resources.all_off());
  }
  {
    // A packet RAM slot that never reports: PacketTimeout after 100 ms.
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.hw.packet_status_follows = false;
    rig.hw.poke(R::RamPacketStatus, 1u << 2);   // the AVI slot stuck "on"
    CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p));
    CHECK(!rig.encoder.post_enable(k1080p) && rig.encoder.last_status() == HdmiStatus::PacketTimeout);
    rig.encoder.post_disable();
    rig.encoder.power_down();
  }
  {
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.hw.recenter_works = false;
    CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p));
    CHECK(!rig.encoder.post_enable(k1080p) && rig.encoder.last_status() == HdmiStatus::RecenterTimeout);
    rig.encoder.post_disable();
    rig.encoder.power_down();
    CHECK(rig.resources.all_off());
  }
}

void dvi_and_frames() {
  {
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    HdmiOutput o;
    o.hdmi_sink = false;
    rig.encoder.set_output(o);
    rig.hw.poke(R::SchedulerControl, 3);   // left in HDMI mode
    CHECK(rig.encoder.pre_configure(k1080p) && rig.encoder.pre_enable(k1080p) && rig.encoder.post_enable(k1080p));
    CHECK((rig.hw.peek(R::SchedulerControl) & 3) == 0);
    CHECK((rig.hw.peek(R::RamPacketConfig) & 0xffff) == 0);   // no infoframes for DVI
  }
  {
    // YUV 4:4:4 limited BT.2020 with HDR: AVI says Y 2, C 3, EC 6, YQ 0; the DRM frame goes to slot 7; a 4K HDMI VIC goes to slot 1 with AVI VIC 0.
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    HdmiOutput o;
    o.format = HdmiFormat::Yuv444;
    o.limited_range = true;
    o.colorimetry = HdmiColorimetry::Bt2020;
    o.hdmi_vic = 1;
    rig.encoder.set_output(o);
    HdrMetadata hdr;
    hdr.eotf = 2;
    hdr.max_cll = 1000;
    rig.encoder.set_hdr(&hdr);
    DisplayMode m = k1080p;
    CHECK(rig.encoder.pre_configure(m) && rig.encoder.pre_enable(m) && rig.encoder.post_enable(m));
    const std::vector<uint32_t> avi = rig.hw.slot(2);
    CHECK(((avi[1] >> 8) & 0xff) == 0x50 && ((avi[1] >> 16) & 0xc0) == 0xc0 && ((avi[1] >> 24) & 0x70) == 0x60 && (avi[2] & 0xff) == 0);
    const std::vector<uint32_t> vendor = rig.hw.slot(1);
    CHECK((vendor[0] & 0xffffff) == 0x050181 && (vendor[1] >> 8) == 0x000c03 && (vendor[2] & 0xff) == 0x20 && ((vendor[2] >> 8) & 0xff) == 1);
    const std::vector<uint32_t> drm = rig.hw.slot(7);
    CHECK((drm[0] & 0xffffff) == 0x1a0187 && ((drm[1] >> 8) & 0xff) == 2);
    CHECK((rig.hw.peek(R::RamPacketConfig) & 0x8e) == 0x8e);
    // Stopping a slot.
    CHECK(rig.encoder.stop_infoframe(kInfoframeDrm) == HdmiStatus::Ok && !(rig.hw.peek(R::RamPacketConfig) & 0x80));
    CHECK(rig.encoder.stop_infoframe(0x7f) == HdmiStatus::BadMode);
  }
  // The builders on their own: checksums, sizes, packing of a full 31-byte frame into the 9 slot words.
  Infoframe f;
  spd_infoframe("Broadcom", "VideoCore-with-a-long-name", f);
  CHECK(f.size == 29 && infoframe_checksum_ok(f) && f.bytes[4] == 'B' && f.bytes[27] == 'a' && f.bytes[28] == 0x09);
  CHECK(audio_infoframe(2, 0, f) && f.size == 14 && f.bytes[4] == 1 && infoframe_checksum_ok(f));
  CHECK(!audio_infoframe(0, 0, f) && !audio_infoframe(9, 0, f));
  CHECK(!hdmi_vendor_infoframe(0, f) && !hdmi_vendor_infoframe(5, f));
  HdrMetadata bad;
  bad.eotf = 8;
  CHECK(!drm_infoframe(bad, f));
  Infoframe full;
  full.size = 31;
  for (uint32_t i = 0; i < 31; ++i) full.bytes[i] = static_cast<uint8_t>(i + 1);
  uint32_t words[kPacketSlotWords];
  CHECK(pack_infoframe(full, words) == 9);
  CHECK(words[0] == 0x030201 && words[1] == 0x07060504 && words[2] == 0x0a0908 && words[3] == 0x0e0d0c0b && words[8] == 0x1f1e1d);
}

// --- D9

void scrambling() {
  Rig rig(HdmiVariant::Bcm2711Hdmi0, 600'000'000);
  rig.ddc.edid = make_edid(true, true);
  rig.ddc.scrambler_locks = false;
  CHECK(rig.encoder.detect() == HdmiConnection::Connected && rig.encoder.sink().scdc);
  DisplayMode m = k4k60;
  CHECK(rig.encoder.check(m) == HdmiModeStatus::Ok);
  CHECK(rig.encoder.pre_configure(m));
  CHECK(rig.log.contains("scdc w 0x20 0x3") && (rig.hw.peek(R::ScramblerCtl) & 1) && rig.encoder.scrambling_enabled());
  CHECK(rig.hw.peek(R::TxPhyTmdsClkWordSel) == 3 && rig.resources.rate(rig.device, "bvb") == 300'000'000);
  // The check runs 1000 ms later; the sink has not locked: TMDS_Config is written again.
  rig.log.clear();
  rig.encoder.scrambling_poll();
  CHECK(!rig.log.contains("scdc w 0x20 0x3"));
  rig.time.advance(kScramblingCheckUs);
  rig.encoder.scrambling_poll();
  CHECK(rig.log.contains("scdc w 0x20 0x3") && rig.encoder.scrambling_check_pending());
  // The sink locks: the next check stops checking.
  rig.ddc.scdc[0x21] = 1;
  rig.time.advance(kScramblingCheckUs);
  rig.encoder.scrambling_poll();
  CHECK(!rig.encoder.scrambling_check_pending());
  CHECK(rig.encoder.pre_enable(m) && rig.encoder.post_enable(m));
  // The sink was unplugged and lost its scrambling bit: detection asks for a retrain.
  rig.ddc.scdc[0x20] = 0;
  CHECK(rig.encoder.detect() == HdmiConnection::Connected && rig.encoder.needs_retrain());
  rig.ddc.scdc[0x20] = 3;
  CHECK(rig.encoder.detect() == HdmiConnection::Connected && !rig.encoder.needs_retrain());
  rig.encoder.post_disable();
  rig.log.clear();
  rig.encoder.power_down();
  CHECK(rig.log.in_order({"hdmi w 0x1c4 0x0", "scdc w 0x20 0x0"}) && !rig.encoder.scrambling_enabled() && rig.ddc.scdc[0x20] == 0);
  CHECK(rig.resources.all_off() && rig.hw.regs.bad_accesses() == 0);
  // Without a DDC bus the sink cannot be told: such modes are refused.
  Rig no_ddc(HdmiVariant::Bcm2711Hdmi0, 600'000'000, false);
  m = k4k60;
  CHECK(no_ddc.encoder.check(m) == HdmiModeStatus::NeedsScrambling);
}

// --- D10

struct FakeHpd final : IHotplugLine {
  bool state = false;
  bool connected() override { return state; }
};

void detection() {
  {
    Rig rig(HdmiVariant::Bcm2711Hdmi0);
    rig.ddc.edid = make_edid(true, false);
    CHECK(rig.encoder.detect() == HdmiConnection::Connected);
    CHECK(rig.encoder.edid().size() == 256 && rig.encoder.sink().hdmi && rig.encoder.sink().max_tmds_hz == 300'000'000);
    CHECK(rig.encoder.runtime_references() == 0 && rig.resources.all_off());   // powered only around the detection
    rig.hw.connected = false;
    CHECK(rig.encoder.detect() == HdmiConnection::Disconnected && rig.encoder.edid().size() == 0 && !rig.encoder.sink().hdmi);
    // Connected but the EDID cannot be read: still connected, no capabilities.
    rig.hw.connected = true;
    rig.ddc.present = false;
    CHECK(rig.encoder.detect() == HdmiConnection::Connected && rig.encoder.edid().size() == 0);
  }
  {
    // hpd-gpios wins over the controller.
    FakeHpd hpd;
    Rig rig(HdmiVariant::Bcm2712Hdmi0, 600'000'000, true, &hpd);
    CHECK(rig.encoder.detect() == HdmiConnection::Disconnected);
    hpd.state = true;
    rig.hw.connected = false;
    CHECK(rig.encoder.detect() == HdmiConnection::Connected);
  }
  {
    // BCM2835 without hpd-gpios: a DDC probe first, then the HOTPLUG bit.
    Rig rig(HdmiVariant::Bcm2835);
    rig.hw.connected = false;
    rig.ddc.edid = make_edid(true, false);
    CHECK(rig.encoder.detect() == HdmiConnection::Connected && rig.encoder.edid().size() == 256);
    rig.ddc.edid.clear();
    CHECK(rig.encoder.detect() == HdmiConnection::Disconnected);
    rig.hw.connected = true;
    CHECK(rig.encoder.detect() == HdmiConnection::Connected);
    // The HSM stopped: detection cannot power the controller.
    rig.resources.set_rate(rig.device, "hdmi", 0);
    CHECK(rig.encoder.detect() == HdmiConnection::Unknown && rig.resources.all_off());
  }
}

void take_over() {
  Rig rig(HdmiVariant::Bcm2711Hdmi0);
  rig.hw.poke(R::VidCtl, 1u << 31);   // left running by the firmware
  CHECK(rig.encoder.take_over());
  CHECK(!rig.log.contains(rig.res("reset_assert", "")) && rig.clocks("hdmi") == 1 && rig.clocks("audio") == 1 && rig.clocks("bvb") == 1);
  CHECK(rig.hw.writes_to(R::VidCtl).empty());   // nothing written yet: the CRTC disable sequence comes next
  rig.encoder.post_disable();
  rig.encoder.power_down();
  CHECK(rig.resources.all_off() && rig.resources.unbalanced == 0 && rig.encoder.runtime_references() == 0);
  CHECK(rig.log.contains("scdc w 0x20 0x0"));   // a 600 MHz port is assumed scrambling at bind
  // A failing clock leaves nothing held.
  Rig bad(HdmiVariant::Bcm2711Hdmi0);
  bad.resources.fail("clock_enable", "bvb", driver::ResourceStatus::Failed);
  CHECK(!bad.encoder.take_over() && bad.resources.all_off() && bad.encoder.runtime_references() == 0);
}

void runtime_references() {
  Rig rig(HdmiVariant::Bcm2711Hdmi0);
  CHECK(rig.encoder.runtime_get() == HdmiStatus::Ok && rig.encoder.runtime_get() == HdmiStatus::Ok);
  CHECK(rig.log.in_order({rig.res("clock_enable", "hdmi")}) && rig.clocks("hdmi") == 1);   // resumed once
  rig.encoder.runtime_put();
  CHECK(rig.clocks("hdmi") == 1);
  rig.encoder.runtime_put();
  CHECK(rig.clocks("hdmi") == 0 && rig.hw.peek(R::RamPacketConfig) == 0);
  rig.encoder.runtime_put();   // unbalanced put: ignored
  CHECK(rig.resources.unbalanced == 0);
}

}  // namespace

int main() {
  placement();
  mode_math();
  sink_caps();
  phy_bcm2711();
  phy_bcm2712();
  phy_bcm2835();
  enable_bcm2711();
  csc_variants();
  bcm2835_flow();
  bcm2712_disable();
  failures();
  dvi_and_frames();
  scrambling();
  detection();
  take_over();
  runtime_references();
  if (g_failed) {
    printf("Vc4DisplayHdmiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayHdmiTest: all passed\n");
  return 0;
}
