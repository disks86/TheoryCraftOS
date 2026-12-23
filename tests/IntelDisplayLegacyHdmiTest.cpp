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

// HDMI and DVI ports and infoframes (DisplayLegacy.md section 12.12) against the register model: the layout and register of every
// platform's ports, TMDS limits and the 12 bpc rule, the prepared values (pipe select per layout, range, sync, colour format, HDMI
// mode), the enable writes of G4x, Ibex Peak (double write, the 12 bpc pixel-multiplier repeat), Cougar Point (12 bpc through
// TRANS_CHICKEN1) and Valleyview/Cherryview (the PHY first: used clock channel, the HDMI signal levels including lane 3's TX_DW4, the
// Cherryview margin 102), the disable with the Ibex Peak transcoder-A workaround and the underrun reporting around it, and the
// infoframe units: the word packing and zero padding of a real AVI packet (built by hardware::Hdmi::avi_infoframe), select/offset/
// enable/frequency handling, GCP before its enable, G4x's shared unit refusing a second port, the Haswell per-type buffers, and the
// failure paths (oversized packets, bad checksums, GCP on G4x, wrong targets and platforms).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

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

static constexpr uint8_t kDpio = 0x12;

static void test_layouts() {
  CHECK(*hdmi_port_layout(make_chip(Platform::G45), 1) == HdmiPortLayout::G4x && hdmi_port_register(make_chip(Platform::GM45), 2)->offset == 0x61160);
  CHECK(!hdmi_port_layout(make_chip(Platform::G45), 3) && !hdmi_port_layout(make_chip(Platform::I965G), 1));
  CHECK(*hdmi_port_layout(make_chip(Platform::Ironlake, Pch::IbexPeak), 3) == HdmiPortLayout::Ibx);
  CHECK(hdmi_port_register(make_chip(Platform::SandyBridge, Pch::CougarPoint), 1)->offset == 0xE1140);
  CHECK(hdmi_port_register(make_chip(Platform::IvyBridge, Pch::CougarPoint), 2)->offset == 0xE1150);
  CHECK(hdmi_port_register(make_chip(Platform::IvyBridge, Pch::CougarPoint), 3)->offset == 0xE1160);
  CHECK(hdmi_port_register(make_chip(Platform::Valleyview), 2)->offset == 0x1E1160 && !hdmi_port_layout(make_chip(Platform::Valleyview), 3));
  CHECK(hdmi_port_register(make_chip(Platform::Cherryview), 3)->offset == 0x1E116C);
  CHECK(!hdmi_port_layout(make_chip(Platform::Haswell, Pch::LynxPointH), 1));   // DDI ports: IntelDisplayLegacyDdi
  CHECK(!hdmi_port_layout(make_chip(Platform::G45), 0) && !hdmi_port_layout(make_chip(Platform::G45), 4));

  CHECK(hdmi_max_tmds_khz(Platform::G45) == 165000 && hdmi_max_tmds_khz(Platform::IvyBridge) == 225000);
  CHECK(hdmi_max_tmds_khz(Platform::Cherryview) == 225000 && hdmi_max_tmds_khz(Platform::Broadwell) == 300000);
  CHECK(hdmi_max_tmds_khz(Platform::Broadwell, 165000) == 165000 && hdmi_max_tmds_khz(Platform::G45, 300000) == 165000);
  const Chip cpt = make_chip(Platform::SandyBridge, Pch::CougarPoint);
  CHECK(hdmi_mode_valid(cpt, 148500, 12) == HdmiModeCheck::Ok);              // 222750 kHz TMDS
  CHECK(hdmi_mode_valid(cpt, 150001, 12) == HdmiModeCheck::ClockTooHigh);
  CHECK(hdmi_mode_valid(cpt, 225000, 8) == HdmiModeCheck::Ok);
  CHECK(hdmi_mode_valid(make_chip(Platform::Valleyview), 148500, 12) == HdmiModeCheck::WrongBpc);
  CHECK(hdmi_mode_valid(make_chip(Platform::G45), 165001, 8) == HdmiModeCheck::ClockTooHigh);
  CHECK(hdmi_mode_valid(cpt, 100000, 10) == HdmiModeCheck::WrongBpc);
  CHECK(hdmi_mode_valid(make_chip(Platform::Haswell, Pch::LynxPointH), 197000, 12) == HdmiModeCheck::Ok);

  HdmiPortSettings s;
  s.pipe = 1;
  s.limited_range = true;
  s.hsync_high = true;
  CHECK(*hdmi_port_value(HdmiPortLayout::G4x, s) ==
        (reg::kSdvoEncodingHdmi | reg::kHdmiColorRange16235 | reg::kSdvoHsyncActiveHigh | reg::kHdmiModeSelectHdmi | reg::kSdvoPipeSelMask));
  CHECK(*hdmi_port_value(HdmiPortLayout::Ibx, s) == (reg::kSdvoEncodingHdmi | reg::kSdvoHsyncActiveHigh | reg::kHdmiModeSelectHdmi | reg::kSdvoPipeSelMask));
  s.pipe = 2;
  s.bpc = 12;
  s.hdmi_sink = false;
  s.vsync_high = true;
  CHECK(*hdmi_port_value(HdmiPortLayout::Cpt, s) ==
        (reg::kSdvoEncodingHdmi | reg::kSdvoHsyncActiveHigh | reg::kSdvoVsyncActiveHigh | reg::kHdmiColorFormat12bpc | (2u << 29)));
  CHECK(!hdmi_port_value(HdmiPortLayout::Chv, s) && !hdmi_port_value(HdmiPortLayout::Ibx, s));   // 12 bpc / pipe C
  s.bpc = 8;
  CHECK(*hdmi_port_value(HdmiPortLayout::Chv, s) ==
        (reg::kSdvoEncodingHdmi | reg::kHdmiColorRange16235 | reg::kSdvoHsyncActiveHigh | reg::kSdvoVsyncActiveHigh | (2u << 24)));
  CHECK(!hdmi_port_value(HdmiPortLayout::Vlv, s));
}

static void test_g4x_port() {
  Rig rig(Platform::G45);
  IntelDisplayLegacyHdmiPort port(rig.io, 2);
  CHECK(port.exists() && port.layout() == HdmiPortLayout::G4x && !port.detected());
  rig.mmio.poke(0x61160, reg::kSdvoDetected);
  CHECK(port.detected());
  CHECK(port.enable() == DisplayStatus::WrongState);   // not prepared
  HdmiPortSettings s;
  s.pipe = 1;
  s.audio = true;
  CHECK(port.prepare(s) == DisplayStatus::Ok);
  const uint32_t v = reg::kSdvoEncodingHdmi | reg::kHdmiModeSelectHdmi | reg::kSdvoPipeSelMask;
  CHECK(rig.mmio.writes_to(0x61160) == std::vector<uint64_t>{v});
  CHECK(port.enable() == DisplayStatus::Ok);
  CHECK(rig.mmio.writes_to(0x61160).back() == (v | reg::kSdvoEnable | reg::kHdmiAudioEnable) && port.enabled());
  CHECK(port.prepare(s) == DisplayStatus::WrongState);   // already on
  CHECK(port.disable() == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x61160) == v && !port.enabled());
  s.pipe = 2;
  CHECK(port.prepare(s) == DisplayStatus::InvalidArgument);
  IntelDisplayLegacyHdmiPort none(rig.io, 3);
  CHECK(!none.exists() && none.prepare(s) == DisplayStatus::WrongPlatform && none.enable() == DisplayStatus::WrongPlatform);
}

static void test_pch_ports() {
  {  // IBX: enabled twice; 12 bpc with a pixel multiplier: off and twice on again.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    IntelDisplayLegacyHdmiPort port(rig.io, 1);
    HdmiPortSettings s;
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok);
    const uint32_t v = reg::kSdvoEncodingHdmi | reg::kHdmiModeSelectHdmi;
    CHECK(rig.mmio.writes_to(0xE1140) == (std::vector<uint64_t>{v, v | reg::kSdvoEnable, v | reg::kSdvoEnable}));
    CHECK(port.disable() == DisplayStatus::Ok);
    rig.mmio.clear_log();
    s.bpc = 12;
    s.pixel_multiplier = 2;
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok);
    const uint32_t w = v | reg::kHdmiColorFormat12bpc;
    const uint32_t on = w | reg::kSdvoEnable;
    CHECK(rig.mmio.writes_to(0xE1140) == (std::vector<uint64_t>{w, on, on, w, on, on}));
  }
  {  // IBX pipe B disable: the port is moved to pipe A, enabled twice, disabled, and a vblank of pipe A is waited for.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    DisplayInterrupts irq(rig.io, {});
    irq.install();
    rig.mmio.poke(0x70008, reg::kTransconfEnable | reg::kTransconfStateEnable);
    rig.mmio.define(0x70040).on_read([](uint64_t v) { return v + 1; });   // the frame counter moves
    IntelDisplayLegacyHdmiPort port(rig.io, 3);
    HdmiPortSettings s;
    s.pipe = 1;
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok);
    rig.mmio.clear_log();
    CHECK(port.disable(&irq) == DisplayStatus::Ok);
    const uint32_t b = reg::kSdvoEncodingHdmi | reg::kHdmiModeSelectHdmi | reg::kSdvoPipeSelMask;
    const uint32_t a = b & ~reg::kSdvoPipeSelMask;
    CHECK(rig.mmio.writes_to(0xE1160) == (std::vector<uint64_t>{b, a | reg::kSdvoEnable, a | reg::kSdvoEnable, a}));
    CHECK(rig.mmio.read_count(0x70040) >= 2);
    CHECK(irq.underrun_reporting(kPipeA));   // switched on again
    // Pipe A not reporting before: left off.
    CHECK(irq.set_underrun_reporting(kPipeA, false) == DisplayStatus::Ok);
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok && port.disable(&irq) == DisplayStatus::Ok);
    CHECK(!irq.underrun_reporting(kPipeA));
    // Without an interrupt object the workaround still runs.
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok);
    rig.mmio.clear_log();
    CHECK(port.disable() == DisplayStatus::Ok && rig.mmio.writes_to(0xE1160).size() == 4);
  }
  {  // CPT 12 bpc: enabled at 8 bpc with HDMIUNIT_GC_DISABLE, then switched to 12 bpc and the chicken bit cleared.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    rig.mmio.poke(0xF2060, 0x10);
    IntelDisplayLegacyHdmiPort port(rig.io, 2);
    HdmiPortSettings s;
    s.pipe = 2;
    s.bpc = 12;
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok);
    const uint32_t v = reg::kSdvoEncodingHdmi | reg::kHdmiModeSelectHdmi | reg::kHdmiColorFormat12bpc | (2u << 29);
    CHECK(rig.mmio.writes_to(0xE1150) ==
          (std::vector<uint64_t>{v, (v & ~reg::kSdvoColorFormatMask.mask()) | reg::kSdvoEnable, v | reg::kSdvoEnable}));
    CHECK(rig.mmio.writes_to(0xF2060) == (std::vector<uint64_t>{0x10u | reg::kTransChicken1HdmiunitGcDisable, 0x10u}));
    // The writes in order: chicken on, the 8 bpc enable, the 12 bpc value, chicken off.
    CHECK(rig.mmio.wrote_in_order({{0xF2060, 0x410}, {0xE1150, (v & ~reg::kSdvoColorFormatMask.mask()) | reg::kSdvoEnable},
                                    {0xE1150, v | reg::kSdvoEnable}, {0xF2060, 0x10}}));
    CHECK(port.disable() == DisplayStatus::Ok && rig.mmio.peek(0xE1150) == v);
    // 8 bpc: one write, no chicken bit.
    Rig eight(Platform::SandyBridge, Pch::CougarPoint);
    IntelDisplayLegacyHdmiPort p8(eight.io, 1);
    HdmiPortSettings e;
    CHECK(p8.prepare(e) == DisplayStatus::Ok && p8.enable() == DisplayStatus::Ok && eight.mmio.writes_to(0xE1140).size() == 2);
    CHECK(eight.mmio.writes_to(0xF0060).empty());
  }
}

static void test_vlv_chv_ports() {
  {
    Rig rig(Platform::Valleyview);
    IntelDisplayLegacyHdmiPort port(rig.io, 1);
    HdmiPortSettings s;
    s.pipe = 1;
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x8220) == 0x003000C4u);       // PCS_DW8 group: the used clock channel of pipe B
    CHECK(rig.boxes.iosf(kDpio, 0x8290) == 0x2B245F5Fu);       // TX_DW4 group
    CHECK(rig.boxes.iosf(kDpio, 0x0690) == 0x2B247878u);       // TX3_DW4: lane 3
    CHECK(rig.boxes.iosf(kDpio, 0x8288) == 0x5578B83Au);       // TX_DW2 group
    CHECK(rig.boxes.iosf(kDpio, 0x8224) == 0x00002000u);       // PCS_DW9 group
    CHECK((rig.mmio.peek(0x1E1140) & reg::kSdvoEnable) != 0);
    // Lane 3's value comes after the group value, so it is not overwritten.
    std::vector<uint32_t> order;
    for (const auto& r : rig.boxes.iosf_requests()) {
      if (r.port == kDpio && r.opcode == 0x01 && (r.address == 0x8290 || r.address == 0x0690)) order.push_back(r.address);
    }
    CHECK(order == (std::vector<uint32_t>{0x8290, 0x0690}));
    CHECK(port.disable() == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(kDpio, 0x8200) == 0 && rig.boxes.iosf(kDpio, 0x8204) == 0x00E00060u);   // PCS_DW0/DW1 after disable
    // Lanes that never report ready.
    Rig slow(Platform::Valleyview);
    slow.mmio.poke(0x186014, 0xF);
    IntelDisplayLegacyHdmiPort sp(slow.io, 1);
    CHECK(sp.prepare(s) == DisplayStatus::Ok && sp.enable() == DisplayStatus::Timeout);
    // No sideband: the PHY cannot be programmed and the port stays off.
    Rig nosb(Platform::Valleyview, Pch::None, false, false, false);
    IntelDisplayLegacyHdmiPort np(nosb.io, 2);
    CHECK(np.prepare(s) == DisplayStatus::Ok && np.enable() == DisplayStatus::NoSideband && !np.enabled());
  }
  {
    Rig rig(Platform::Cherryview);
    IntelDisplayLegacyHdmiPort port(rig.io, 3);
    HdmiPortSettings s;
    s.pipe = 2;
    s.port_clock_khz = 148500;
    CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable() == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(0x1E116C) & (reg::kSdvoEnable | (3u << 24))) == (reg::kSdvoEnable | (2u << 24)));
    bool margin = false;
    for (const auto& r : rig.boxes.iosf_requests()) margin |= r.port == 0x1A && r.opcode == 0x01 && ((r.data >> 16) & 0xFF) == 102;
    CHECK(margin);   // TX_DW2 margin 102 (section 12.21)
  }
}

// A real AVI packet for 1920x1080p60 (VIC 16).
static void avi_packet(uint8_t* out) {
  HdmiMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920;
  m.vdisplay = 1080;
  m.htotal = 2200;
  m.vtotal = 1125;
  Hdmi::avi_infoframe(m, ByteView(out, Hdmi::kAviBytes));
}

static uint32_t word_of(const uint8_t* p, uint32_t size, uint32_t i) {
  uint32_t w = 0;
  for (uint32_t b = 0; b < 4; ++b) w |= (4 * i + b < size ? uint32_t{p[4 * i + b]} : 0u) << (8 * b);
  return w;
}

static void test_infoframes_shared() {
  uint8_t avi[Hdmi::kAviBytes];
  avi_packet(avi);
  CHECK(avi[0] == 0x82 && avi[7] == 16);   // VIC 16 in data byte 4
  uint8_t spd[29] = {0x83, 0x01, 25};
  const char vendor_name[] = "TCOS";
  for (int i = 0; i < 4; ++i) spd[4 + i] = static_cast<uint8_t>(vendor_name[i]);
  uint32_t sum = 0;
  for (uint8_t b : spd) sum += b;
  spd[3] = static_cast<uint8_t>(0x100 - (sum & 0xFF));
  {  // Cougar Point transcoder B: no port select, GCP before its enable, AVI then SPD.
    Rig rig(Platform::SandyBridge, Pch::CougarPoint);
    InfoframeSet set;
    set.avi = ConstByteView(avi, sizeof avi);
    set.spd = ConstByteView(spd, sizeof spd);
    set.gcp.send = true;
    set.gcp.color_indication = true;
    CHECK(infoframes_set(rig.io, InfoframeTarget{2, 1}, set) == DisplayStatus::Ok);
    const auto data = rig.mmio.writes_to(0xE1208);
    CHECK(data.size() == 16);
    for (uint32_t i = 0; i < 8; ++i) CHECK(data[i] == word_of(avi, sizeof avi, i));   // padded with zero words to 32 bytes
    CHECK(data[5] == 0 && data[7] == 0);
    for (uint32_t i = 0; i < 8; ++i) CHECK(data[8 + i] == word_of(spd, sizeof spd, i));
    CHECK(rig.mmio.peek(0xE1210) == 4);   // GCP colour indication
    const uint32_t ctl = static_cast<uint32_t>(rig.mmio.peek(0xE1200));
    CHECK(ctl == (reg::kVideoDipEnable | reg::kVideoDipEnableGcp | reg::kVideoDipEnableAvi | reg::kVideoDipEnableSpd | reg::kVideoDipSelectSpd |
                  reg::kVideoDipFreqVsync));
    CHECK(rig.mmio.wrote_in_order({{0xE1210, 4}, {0xE1200, reg::kVideoDipEnable | reg::kVideoDipEnableGcp}}));
    // The select and data offset come before the data of each packet, with that type's enable off.
    const auto ctls = rig.mmio.writes_to(0xE1200);
    CHECK(ctls.size() == 2 + 2 * 2);
    CHECK((ctls[2] & reg::kVideoDipSelectMask.mask()) == reg::kVideoDipSelectAvi && !(ctls[2] & reg::kVideoDipEnableAvi) && (ctls[2] & 0xF) == 0);
    CHECK((ctls[4] & reg::kVideoDipSelectMask.mask()) == reg::kVideoDipSelectSpd && (ctls[4] & reg::kVideoDipEnableAvi));
    CHECK(infoframes_enabled(rig.io, InfoframeTarget{2, 1}) && !infoframes_enabled(rig.io, InfoframeTarget{2, 0}));
    // A second set replaces the packets: only AVI.
    InfoframeSet only;
    only.avi = set.avi;
    CHECK(infoframes_set(rig.io, InfoframeTarget{2, 1}, only) == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(0xE1200) & (reg::kVideoDipEnableSpd | reg::kVideoDipEnableGcp)) == 0 && (rig.mmio.peek(0xE1200) & reg::kVideoDipEnableAvi));
    CHECK(infoframes_off(rig.io, InfoframeTarget{2, 1}) == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(0xE1200) & (reg::kVideoDipEnable | reg::kVideoDipEnableAvi)) == 0);
  }
  {  // Ibex Peak writes the port select.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    InfoframeSet set;
    set.avi = ConstByteView(avi, sizeof avi);
    CHECK(infoframes_set(rig.io, InfoframeTarget{3, 0}, set) == DisplayStatus::Ok);
    CHECK(reg::kVideoDipPortMask.take(static_cast<uint32_t>(rig.mmio.peek(0xE0200))) == 3);
  }
  {  // G4x: one shared unit, no GCP; a second port is refused while the first is on, and turning it "off" leaves the first.
    Rig rig(Platform::G45);
    InfoframeSet set;
    set.avi = ConstByteView(avi, sizeof avi);
    CHECK(infoframes_set(rig.io, InfoframeTarget{1, 0}, set) == DisplayStatus::Ok);
    CHECK(reg::kVideoDipPortMask.take(static_cast<uint32_t>(rig.mmio.peek(0x61170))) == 1 && rig.mmio.writes_to(0x61178).size() == 8);
    CHECK(infoframes_set(rig.io, InfoframeTarget{2, 1}, set) == DisplayStatus::WrongState);
    CHECK(infoframes_off(rig.io, InfoframeTarget{2, 1}) == DisplayStatus::Ok && infoframes_enabled(rig.io, InfoframeTarget{1, 0}));
    CHECK(!infoframes_enabled(rig.io, InfoframeTarget{2, 0}));
    CHECK(infoframes_off(rig.io, InfoframeTarget{1, 0}) == DisplayStatus::Ok && !infoframes_enabled(rig.io, InfoframeTarget{1, 0}));
    CHECK(infoframes_set(rig.io, InfoframeTarget{2, 1}, set) == DisplayStatus::Ok);   // now free
    InfoframeSet gcp;
    gcp.gcp.send = true;
    CHECK(infoframes_set(rig.io, InfoframeTarget{2, 1}, gcp) == DisplayStatus::InvalidArgument);
  }
  {  // Valleyview pipe B: its own unit at 0x1E1170.
    Rig rig(Platform::Valleyview);
    InfoframeSet set;
    set.avi = ConstByteView(avi, sizeof avi);
    CHECK(infoframes_set(rig.io, InfoframeTarget{2, 1}, set) == DisplayStatus::Ok);
    CHECK(rig.mmio.writes_to(0x1E1174).size() == 8 && reg::kVideoDipPortMask.take(static_cast<uint32_t>(rig.mmio.peek(0x1E1170))) == 2);
  }
  {  // Failures: oversized, bad checksum, too short, wrong targets and platforms.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    uint8_t big[33] = {0x81};
    InfoframeSet set;
    set.vendor = ConstByteView(big, sizeof big);
    CHECK(infoframes_set(rig.io, InfoframeTarget{1, 0}, set) == DisplayStatus::InvalidArgument);
    uint8_t bad[17];
    avi_packet(bad);
    bad[3] ^= 1;
    InfoframeSet b;
    b.avi = ConstByteView(bad, sizeof bad);
    CHECK(infoframes_set(rig.io, InfoframeTarget{1, 0}, b) == DisplayStatus::InvalidArgument);
    InfoframeSet shortp;
    shortp.avi = ConstByteView(avi, 3);
    CHECK(infoframes_set(rig.io, InfoframeTarget{1, 0}, shortp) == DisplayStatus::InvalidArgument);
    CHECK(rig.mmio.writes().empty());
    uint8_t gamut[28] = {0x0A, 0x80, 0x00};   // a gamut metadata packet has no checksum
    InfoframeSet g;
    g.gamut = ConstByteView(gamut, sizeof gamut);
    CHECK(infoframes_set(rig.io, InfoframeTarget{1, 0}, g) == DisplayStatus::Ok);
    CHECK(infoframes_set(rig.io, InfoframeTarget{1, 3}, g) == DisplayStatus::InvalidArgument);
    Rig gen4(Platform::I965G);
    CHECK(infoframes_set(gen4.io, InfoframeTarget{1, 0}, g) == DisplayStatus::WrongPlatform);
    CHECK(infoframes_off(gen4.io, InfoframeTarget{1, 0}) == DisplayStatus::WrongPlatform && !infoframes_enabled(gen4.io, InfoframeTarget{1, 0}));
  }
}

static void test_infoframes_haswell() {
  uint8_t avi[Hdmi::kAviBytes];
  avi_packet(avi);
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  rig.mmio.poke(0x61200, reg::kVideoDipEnableVscHsw | reg::kVideoDipEnableSpdHsw);
  uint8_t gamut[36] = {0x0A, 0x81, 0x00, 0x11};
  gamut[35] = 0x77;
  InfoframeSet set;
  set.avi = ConstByteView(avi, sizeof avi);
  set.gamut = ConstByteView(gamut, sizeof gamut);
  set.gcp.send = true;
  set.gcp.default_phase = true;
  CHECK(infoframes_set(rig.io, InfoframeTarget{0, 1}, set) == DisplayStatus::Ok);   // transcoder B
  CHECK(rig.mmio.peek(0x61200) == (reg::kVideoDipEnableGcpHsw | reg::kVideoDipEnableAviHsw | reg::kVideoDipEnableGmpHsw));
  CHECK(rig.mmio.peek(0x61210) == 2);
  for (uint32_t i = 0; i < 8; ++i) CHECK(rig.mmio.peek(0x61220 + 4 * i) == word_of(avi, sizeof avi, i));
  for (uint32_t i = 0; i < 9; ++i) CHECK(rig.mmio.peek(0x612E0 + 4 * i) == word_of(gamut, sizeof gamut, i));
  CHECK(rig.mmio.writes_to(0x61220 + 4 * 8).empty());   // the AVI buffer gets 32 bytes, the gamut one 36
  CHECK(rig.mmio.writes_to(0x61200).front() == 0);       // every type off first
  CHECK(infoframes_enabled(rig.io, InfoframeTarget{0, 1}));
  CHECK(infoframes_off(rig.io, InfoframeTarget{0, 1}) == DisplayStatus::Ok && rig.mmio.peek(0x61200) == 0);
  uint8_t big[37] = {0x0A};
  InfoframeSet b;
  b.gamut = ConstByteView(big, sizeof big);
  CHECK(infoframes_set(rig.io, InfoframeTarget{0, 0}, b) == DisplayStatus::InvalidArgument);
  CHECK(infoframes_set(rig.io, InfoframeTarget{0, 3}, set) == DisplayStatus::InvalidArgument);   // the eDP transcoder has no HDMI
}

int main() {
  test_layouts();
  test_g4x_port();
  test_pch_ports();
  test_vlv_chv_ports();
  test_infoframes_shared();
  test_infoframes_haswell();
  if (g_failed) {
    printf("IntelDisplayLegacyHdmiTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyHdmiTest: all passed\n");
  return 0;
}
