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

// The HPO HDMI FRL engines (DisplayCore.md 12.13, Sequences.md section 2, Dcn60.md 14) against register models of DCN 3.0, 3.1.2, 3.2,
// 4.0.1 and 6.0 and a modelled SCDC sink: the generated tables (rates, ACR rows), the link capability, FFE presets and fallback steps,
// the link encoder (set-up with and without IPS v2, training patterns, output, disable), the stream encoder (enable with the reset wait,
// attributes in both FIFO layouts, unblank and blank, info packets and the CVTEM PPS through the encoder's own VPG, dynamic metadata,
// audio), HDMISTREAMCLK per generation, one training attempt with every lane request, the run-time HPD RX handling, and the whole link
// bring-up with retries and rate fallback, with the failure paths of each.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "FakeAmdDisplayFrlSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayFrlTraining.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoFrl.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeFrlPhy;
using amd_display_test::FakeFrlSink;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using O = AmdDisplayFrlOutcome;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayIdentity id;
  AmdDisplayRegisterMap map;
  AmdDisplayHpoFrlLinkEncoder link;
  AmdDisplayHpoFrlStreamEncoder stream;
  AmdDisplayPixelClock clock;
  FakeFrlSink sink{time};
  FakeFrlPhy phy;
  AmdDisplayFrlTrainer trainer{link, phy, sink, time};
  explicit Rig(AmdDisplayIdentity identity)
      : id(identity), map(mmio, amd_display_register_table(identity.version), amd_display_default_segments(identity)), link(map, time, identity),
        stream(map, time, identity), clock(map, time, identity.version) {
    follow(Fd::HdmiTbEncControl_HdmiReset, Fd::HdmiTbEncControl_HdmiResetDone);
    follow(Fd::HdmiStreamEncRampFifo0_FifoReset, Fd::HdmiStreamEncRampFifo0_FifoResetDone);
    if (map.has_field(Fd::OtgPixelRateCntl_Dtbclkdto0EnableStatus))
      for (uint32_t otg = 0; otg < 4; ++otg) follow(Fd::OtgPixelRateCntl_DtbclkDto0Enable, Fd::OtgPixelRateCntl_Dtbclkdto0EnableStatus, otg);
  }
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), map.field(f).place(v), map.field(f).mask()); }
  // A RESET / RESET_DONE pair: RESET_DONE follows RESET.
  void follow(Fd reset, Fd done, uint32_t instance = 0) {
    if (!map.has_field(reset) || !map.has(kAmdDisplayFieldRegister[uint32_t(reset)], instance)) return;
    const uint64_t reg = at(reset, instance);
    const driver::RegisterField r = map.field(reset), d = map.field(done);
    const uint64_t done_reg = at(done, instance);
    mmio.define(reg).on_write([this, r, d, done_reg](uint64_t v) {
      if (r.take(uint32_t(v))) mmio.poke_bits(done_reg, d.mask(), 0);
      else mmio.poke_bits(done_reg, 0, d.mask());
    });
  }
  std::vector<uint64_t> written() const {
    std::vector<uint64_t> out;
    for (const auto& w : mmio.writes()) out.push_back(w.offset);
    return out;
  }
  // The values written to the VPG data register (the header and payload dwords of each packet) and the slot indices.
  std::vector<uint32_t> data_writes(uint32_t vpg) const {
    std::vector<uint32_t> out;
    for (const auto& v : mmio.writes_to(at(R::VpgGenericPacketData, vpg))) out.push_back(uint32_t(v));
    return out;
  }
  std::vector<uint32_t> indices(uint32_t vpg) const {
    std::vector<uint32_t> out;
    const driver::RegisterField f = map.field(Fd::VpgGenericPacketAccessCtrl_VpgGenericDataIndex);
    for (const auto& v : mmio.writes_to(at(R::VpgGenericPacketAccessCtrl, vpg))) out.push_back(f.take(uint32_t(v)));
    return out;
  }
  AmdDisplayFrlPhyLink phy_link(uint32_t rate) const {
    AmdDisplayFrlPhyLink l;
    l.transmitter = 1;
    l.lanes = amd_display_frl_rate(rate)->lanes;
    l.character_khz = amd_display_frl_rate(rate)->character_khz;
    return l;
  }
};

constexpr uint32_t le32(const uint8_t* b) { return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24; }

// --- Tables and arithmetic -----------------------------------------------------------------------------------------------------------

void test_tables() {
  CHECK(kAmdDisplayFrlRateCount == 9 && kAmdDisplayFrlAcrCount == 8);
  CHECK(amd_display_frl_rate(0) == nullptr && amd_display_frl_rate(10) == nullptr);
  const AmdDisplayFrlRate* r1 = amd_display_frl_rate(1);
  CHECK(r1 && r1->gbps == 3 && r1->lanes == 3 && r1->character_khz == 166667);
  const AmdDisplayFrlRate* r3 = amd_display_frl_rate(3);
  CHECK(r3 && r3->gbps == 6 && r3->lanes == 4 && r3->character_khz == 333333);
  const AmdDisplayFrlRate* r9 = amd_display_frl_rate(9);
  CHECK(r9 && r9->gbps == 24 && r9->character_khz == 1333333);
  // ACR: both spellings of a clock, every row on the ACR relation CTS = clock x N / (128 x rate) within rounding.
  CHECK(amd_display_frl_acr(166666) == amd_display_frl_acr(166667) && amd_display_frl_acr(166667) != nullptr);
  CHECK(amd_display_frl_acr(166668) == nullptr && amd_display_frl_acr(0) == nullptr);
  const AmdDisplayFrlAcrRow* a = amd_display_frl_acr(666667);
  CHECK(a && a->n_cts[0] == 3072 && a->n_cts[1] == 500000 && a->n_cts[2] == 3969 && a->n_cts[3] == 468750 && a->n_cts[4] == 4752 && a->n_cts[5] == 515625);
  const AmdDisplayFrlAcrRow* top = amd_display_frl_acr(1333333);
  CHECK(top && top->n_cts[5] == 1031250);
  for (uint32_t i = 0; i < kAmdDisplayFrlAcrCount; ++i) {
    const AmdDisplayFrlAcrRow& row = kAmdDisplayFrlAcr[i];
    const uint32_t rates[3] = {32000, 44100, 48000};
    for (uint32_t k = 0; k < 3; ++k) {
      const uint64_t exact = uint64_t(row.high_khz) * 1000 * row.n_cts[2 * k] / (128ull * rates[k]);
      const uint64_t cts = row.n_cts[2 * k + 1];
      CHECK((exact > cts ? exact - cts : cts - exact) * 100000 < cts);
    }
  }
  // Every rate's character clock has an ACR row.
  for (uint32_t i = 0; i < kAmdDisplayFrlRateCount; ++i) CHECK(amd_display_frl_acr(kAmdDisplayFrlRates[i].character_khz) != nullptr);
}

void test_rates() {
  AmdDisplayFrlEncoderCaps none, all;
  all.frl_8g = all.frl_10g = all.frl_12g = all.frl_16g = all.frl_20g = true;
  CHECK(amd_display_frl_link_rate(none, 9) == 3);   // 6 Gb/s x 4 without flags
  CHECK(amd_display_frl_link_rate(all, 9) == 8);    // 20 Gb/s: no 24 Gb/s flag
  CHECK(amd_display_frl_link_rate(all, 6) == 6 && amd_display_frl_link_rate(all, 2) == 2 && amd_display_frl_link_rate(all, 0) == 0);
  CHECK(amd_display_frl_link_rate(all, 200) == 8);
  AmdDisplayFrlEncoderCaps twelve;
  twelve.frl_8g = twelve.frl_10g = twelve.frl_12g = true;
  CHECK(amd_display_frl_link_rate(twelve, 8) == 6 && amd_display_frl_link_rate(twelve, 5) == 5);
  CHECK(amd_display_frl_lower_rate(6) == 5 && amd_display_frl_lower_rate(3) == 2 && amd_display_frl_lower_rate(1) == 0 &&
        amd_display_frl_lower_rate(0) == 0 && amd_display_frl_lower_rate(10) == 0);
  CHECK(amd_display_frl_max_ffe(6) == 3 && amd_display_frl_max_ffe(7) == 7 && amd_display_frl_max_ffe(1) == 3);
  // FFE type from 0x35 and the preset byte.
  CHECK(amd_display_frl_ffe_type(0) == AmdDisplayFrlFfeType::Both);
  CHECK(amd_display_frl_ffe_type(0x02) == AmdDisplayFrlFfeType::PreshootOnly && amd_display_frl_ffe_type(0x04) == AmdDisplayFrlFfeType::DeemphasisOnly);
  CHECK(amd_display_frl_ffe_type(0x0E) == AmdDisplayFrlFfeType::NoFfe);
  CHECK(amd_display_frl_ffe_preset(3, AmdDisplayFrlFfeType::Both) == 0x03);
  CHECK(amd_display_frl_ffe_preset(2, AmdDisplayFrlFfeType::DeemphasisOnly) == 0x22);
  CHECK(amd_display_frl_ffe_preset(7, AmdDisplayFrlFfeType::PreshootOnly) == 0x47);
  CHECK(amd_display_frl_ffe_preset(0, AmdDisplayFrlFfeType::NoFfe) == 0x60);
  CHECK(amd_display_frl_ffe_preset(0x3F, AmdDisplayFrlFfeType::Both) == 0x1F);   // bits [4:0] only, never bit 7
  // The transmitter call's clock: character clock / 10 (Dcn60.md 14.1's table).
  CHECK(amd_display_frl_phy_clock_10khz(1) == 16666 && amd_display_frl_phy_clock_10khz(3) == 33333 && amd_display_frl_phy_clock_10khz(4) == 44444);
  CHECK(amd_display_frl_phy_clock_10khz(6) == 66666 && amd_display_frl_phy_clock_10khz(7) == 88888 && amd_display_frl_phy_clock_10khz(8) == 111111);
  CHECK(amd_display_frl_phy_clock_10khz(0) == 0);
  // Unblank clock.
  CHECK(amd_display_frl_unblank_pixel_khz(1188000, 4, false) == 297000 && amd_display_frl_unblank_pixel_khz(1188000, 2, false) == 594000);
  CHECK(amd_display_frl_unblank_pixel_khz(594000, 1, true) == 297000 && amd_display_frl_unblank_pixel_khz(594000, 1, false) == 594000);
}

// --- Placement and support -------------------------------------------------------------------------------------------------------

void test_placement() {
  Rig r30(ip(3, 0, 0));
  CHECK(r30.link.supported() && r30.stream.supported());
  // DCN 3.0: HDMI_LINK_ENC_CONTROL at SEG3 0x095B; the encoder's VPG, AFMT and DME are the SEG3 instances (6).
  uint64_t seg3 = 0;
  CHECK(r30.map.offset(R::HdmiLinkEncControl, 0, &seg3));
  CHECK(r30.at(R::HdmiFrlEncMemCtrl) - r30.at(R::HdmiLinkEncControl) == (0x0968 - 0x095B) * 4);
  uint32_t vpg = 99, afmt = 99, dme = 99;
  CHECK(r30.stream.vpg_instance(&vpg) == S::Ok && vpg == 6);
  CHECK(r30.stream.afmt_instance(&afmt) == S::Ok && afmt == 6);
  CHECK(r30.stream.dme_instance(&dme) == S::Ok && dme == 6);
  CHECK(r30.at(R::VpgGenericPacketAccessCtrl, 6) - r30.at(R::HdmiStreamEncClockControl) == (0x0931 - 0x08D3) * 4);
  // DCN 3.1.2: the SEG3 VPG is instance 5.
  Rig r31(ip(3, 1, 2));
  CHECK(r31.stream.vpg_instance(&vpg) == S::Ok && vpg == 5);
  // DCN 4.0.1: instance 4.
  Rig r401(ip(4, 1, 0));
  CHECK(r401.stream.vpg_instance(&vpg) == S::Ok && vpg == 4 && r401.stream.dme_instance(&dme) == S::Ok && dme == 4);
  // The ACR registers by audio rate and the generic line registers of each spelling.
  CHECK(r30.at(R::HdmiTbEncAcrCts, 48) - r30.at(R::HdmiTbEncAcrCts, 32) == 4 * 4);
  CHECK(r30.at(R::HdmiTbEncGenericPacket14Line) - r30.at(R::HdmiTbEncGenericPacket01Line) == 7 * 4);
  // No FRL engine: DCN 3.0.1, DCN 2.0, DCE.
  Rig r301(ip(3, 0, 1));
  CHECK(!r301.link.supported() && !r301.stream.supported() && r301.link.setup(4, false) == S::NotSupported);
  CHECK(r301.stream.enable(0) == S::NotSupported && r301.mmio.writes().empty());
  Rig r20(ip(2, 0, 0));
  CHECK(!r20.link.supported() && r20.stream.vpg_instance(&vpg) == S::NotSupported);
  // DCN 6.0: SEG3 has no default base, so the FRL registers are refused until IP discovery sets it.
  Rig r60(ip(6, 0, 0));
  CHECK(r60.link.supported() && r60.link.setup(4, false) == S::MissingRegister && r60.mmio.writes().empty());
  r60.map.set_segment(3, 0x34C0);
  CHECK(r60.link.setup(4, false) == S::Ok && r60.get(Fd::HdmiLinkEncControl_HdmiLinkEncEnable) == 1);
  // DCN 6.0 lists no VPG in the FRL block (its VPGs 0..3, 5..8 are the DIO's and HPO DP's).
  CHECK(r60.stream.vpg_instance(&vpg) == S::MissingRegister);
}

// --- Link encoder ------------------------------------------------------------------------------------------------------------------

void test_link_encoder() {
  Rig rig(ip(3, 2, 0));
  // Without IPS v2: clock, lane count, the control register three times (reset with enable 0, reset off, enable).
  CHECK(rig.link.setup(4, false) == S::Ok);
  const std::vector<uint64_t> order = rig.written();
  CHECK(order == std::vector<uint64_t>({rig.at(R::HdmiLinkEncClkCtrl), rig.at(R::HdmiFrlEncConfig), rig.at(R::HdmiLinkEncControl),
                                        rig.at(R::HdmiLinkEncControl), rig.at(R::HdmiLinkEncControl)}));
  const auto control = rig.mmio.writes_to(rig.at(R::HdmiLinkEncControl));
  const driver::RegisterField en = rig.map.field(Fd::HdmiLinkEncControl_HdmiLinkEncEnable), rst = rig.map.field(Fd::HdmiLinkEncControl_HdmiLinkEncSoftReset);
  CHECK(en.take(uint32_t(control[0])) == 0 && rst.take(uint32_t(control[0])) == 1);
  CHECK(en.take(uint32_t(control[1])) == 0 && rst.take(uint32_t(control[1])) == 0);
  CHECK(en.take(uint32_t(control[2])) == 1 && rst.take(uint32_t(control[2])) == 0);
  CHECK(rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLaneCount) == 1 && rig.get(Fd::HdmiLinkEncClkCtrl_HdmiLinkEncClockEn) == 1);
  CHECK(rig.link.setup(3, false) == S::Ok && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLaneCount) == 0);
  // IPS v2: the meter buffer memory first, its state waited for.
  rig.mmio.clear_log();
  CHECK(rig.link.setup(4, true) == S::Ok);
  CHECK(rig.written().front() == rig.at(R::HdmiFrlEncMemCtrl) && rig.get(Fd::HdmiFrlEncMemCtrl_MeterbufferMemPwrDis) == 1);
  rig.mmio.clear_log();
  rig.set(Fd::HdmiFrlEncMemCtrl_MeterbufferMemPwrState, 2);
  const uint64_t before = rig.time.now_us();
  CHECK(rig.link.setup(4, true) == S::Timeout && rig.time.now_us() - before >= 1000);
  CHECK(rig.mmio.writes_to(rig.at(R::HdmiLinkEncControl)).empty());
  rig.set(Fd::HdmiFrlEncMemCtrl_MeterbufferMemPwrState, 0);
  // Bad lane counts write nothing.
  rig.mmio.clear_log();
  CHECK(rig.link.setup(2, false) == S::BadArgument && rig.link.setup(5, false) == S::BadArgument && rig.mmio.writes().empty());

  // Training patterns: lanes asking 1..8 get request - 1, the others keep theirs; training enabled; one write.
  rig.set(Fd::HdmiFrlEncConfig_HdmiLinkLane2TrainingPattern, 5);
  const uint8_t requests[4] = {1, 8, 0, 0xE};
  rig.mmio.clear_log();
  CHECK(rig.link.set_training_patterns(ConstByteView(requests, 4)) == S::Ok);
  CHECK(rig.mmio.writes().size() == 1);
  CHECK(rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane0TrainingPattern) == 0 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane1TrainingPattern) == 7);
  CHECK(rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane2TrainingPattern) == 5 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane3TrainingPattern) == 0);
  CHECK(rig.get(Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable) == 1);
  CHECK(rig.link.set_training_patterns(ConstByteView(requests, 2)) == S::BadArgument);
  // Output: training off, RC compression disable on request.
  CHECK(rig.link.enable_output(false) == S::Ok && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable) == 0 &&
        rig.get(Fd::HdmiFrlEncConfig2_HdmiLinkRcCompressDisable) == 0);
  CHECK(rig.link.enable_output(true) == S::Ok && rig.get(Fd::HdmiFrlEncConfig2_HdmiLinkRcCompressDisable) == 1);
  // Disable: patterns 0 with training on, encoder off, clock off, RC compress disable back to 0, in that order.
  rig.mmio.clear_log();
  CHECK(rig.link.disable() == S::Ok);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::HdmiFrlEncConfig), rig.at(R::HdmiLinkEncControl), rig.at(R::HdmiLinkEncClkCtrl),
                                                rig.at(R::HdmiFrlEncConfig2)}));
  CHECK(rig.get(Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable) == 1 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane1TrainingPattern) == 0 &&
        rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane2TrainingPattern) == 0);
  CHECK(rig.get(Fd::HdmiLinkEncControl_HdmiLinkEncEnable) == 0 && rig.get(Fd::HdmiLinkEncClkCtrl_HdmiLinkEncClockEn) == 0 &&
        rig.get(Fd::HdmiFrlEncConfig2_HdmiLinkRcCompressDisable) == 0);
}

// --- Stream encoder ----------------------------------------------------------------------------------------------------------------

void test_stream_enable() {
  Rig rig(ip(3, 2, 0));
  CHECK(rig.stream.enable(2) == S::Ok);
  CHECK(rig.get(Fd::HdmiStreamEncClockControl_HdmiStreamEncClockEn) == 1 && rig.get(Fd::HdmiTbEncControl_HdmiReset) == 0 &&
        rig.get(Fd::HdmiTbEncControl_HdmiTbEncEn) == 0);
  CHECK(rig.get(Fd::HdmiTbEncCrcCntl_HdmiCrcEn) == 1 && rig.get(Fd::HdmiTbEncCrcCntl_HdmiCrcContEn) == 1);
  CHECK(rig.get(Fd::HdmiStreamEncRampFifo2_FifoDbDisable) == 1 && rig.get(Fd::HdmiTbEncDbControl_HdmiDbDisable) == 1);
  CHECK(rig.get(Fd::HdmiStreamEncInputMuxControl_HdmiStreamEncInputMuxSourceSel) == 2);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::HdmiStreamEncClockControl), rig.at(R::HdmiTbEncControl), rig.at(R::HdmiTbEncControl),
                                                rig.at(R::HdmiTbEncCrcCntl), rig.at(R::HdmiStreamEncRampFifo2), rig.at(R::HdmiTbEncDbControl),
                                                rig.at(R::HdmiStreamEncInputMuxControl)}));
  // A reset that never completes: 10 us x 100, nothing after the reset request.
  Rig stuck(ip(3, 2, 0));
  stuck.mmio.define(stuck.at(R::HdmiTbEncControl)).on_write([](uint64_t) {});
  const uint64_t t0 = stuck.time.now_us();
  CHECK(stuck.stream.enable(0) == S::Timeout && stuck.time.now_us() - t0 >= 1000);
  CHECK(stuck.mmio.writes_to(stuck.at(R::HdmiStreamEncInputMuxControl)).empty());
  // An OTG beyond the mux field.
  Rig bad(ip(3, 2, 0));
  CHECK(bad.stream.enable(8) == S::BadArgument && bad.mmio.writes().empty());
  // DCN 4.0.1: no FIFO_DB_DISABLE write.
  Rig r401(ip(4, 1, 0));
  CHECK(r401.stream.enable(1) == S::Ok && r401.mmio.writes_to(r401.at(R::HdmiStreamEncRampFifo2)).empty());
}

void test_stream_attributes() {
  Rig rig(ip(3, 2, 0));
  AmdDisplayFrlStreamAttributes a;
  a.encoding = AmdDisplayPixelEncoding::YCbCr420;
  a.bpc = 10;
  a.odm_segments = 2;
  a.h_active = 3840;
  a.h_blank = 560;
  a.borrow_mode = 2;
  a.max_packets_per_line = 18;
  a.hc_active = 1440;
  a.hc_blank = 210;
  CHECK(rig.stream.set_attributes(a) == S::Ok);
  CHECK(rig.get(Fd::HdmiTbEncPixelFormat_HdmiPixelEncoding) == 2 && rig.get(Fd::HdmiTbEncPixelFormat_HdmiDeepColorDepth) == 1 &&
        rig.get(Fd::HdmiTbEncPixelFormat_HdmiDeepColorEnable) == 1 && rig.get(Fd::HdmiTbEncPixelFormat_HdmiDscMode) == 0);
  CHECK(rig.get(Fd::HdmiStreamEncRampFifo0_FifoPixelEncoding) == 2 && rig.get(Fd::HdmiStreamEncRampFifo0_FifoOdmCombineMode) == 1 &&
        rig.get(Fd::HdmiStreamEncRampFifo0_FifoDscMode) == 0);
  CHECK(rig.get(Fd::HdmiTbEncHActiveBlank_HdmiHActive) == 1920 && rig.get(Fd::HdmiTbEncHActiveBlank_HdmiHBlank) == 280);   // halved for 4:2:0
  CHECK(rig.get(Fd::HdmiTbEncMode_HdmiBorrowMode) == 2 && rig.get(Fd::HdmiTbEncPacketControl_HdmiMaxPacketsPerLine) == 18);
  CHECK(rig.get(Fd::HdmiTbEncHcActiveBlank_HdmiHcActive) == 1440 && rig.get(Fd::HdmiTbEncHcActiveBlank_HdmiHcBlank) == 210);
  CHECK(rig.get(Fd::HdmiTbEncVbiPacketControl1_HdmiGcSend) == 1 && rig.get(Fd::HdmiTbEncVbiPacketControl1_HdmiGcCont) == 1 &&
        rig.get(Fd::HdmiTbEncVbiPacketControl1_HdmiAcpSend) == 0 && rig.get(Fd::HdmiTbEncVbiPacketControl1_HdmiAudioInfoSend) == 1 &&
        rig.get(Fd::HdmiTbEncVbiPacketControl1_HdmiAudioInfoLine) == 2 && rig.get(Fd::HdmiTbEncGcControl_HdmiGcAvmute) == 0);
  // 4:2:2 at 12 bpc: no deep-colour enable; 4 ODM segments = 3.
  a.encoding = AmdDisplayPixelEncoding::YCbCr422;
  a.bpc = 12;
  a.odm_segments = 4;
  CHECK(rig.stream.set_attributes(a) == S::Ok);
  CHECK(rig.get(Fd::HdmiTbEncPixelFormat_HdmiPixelEncoding) == 1 && rig.get(Fd::HdmiTbEncPixelFormat_HdmiDeepColorDepth) == 2 &&
        rig.get(Fd::HdmiTbEncPixelFormat_HdmiDeepColorEnable) == 0 && rig.get(Fd::HdmiStreamEncRampFifo0_FifoOdmCombineMode) == 3);
  // RGB 8 bpc: no halving, depth 0.
  a.encoding = AmdDisplayPixelEncoding::Rgb;
  a.bpc = 8;
  a.odm_segments = 1;
  CHECK(rig.stream.set_attributes(a) == S::Ok && rig.get(Fd::HdmiTbEncHActiveBlank_HdmiHActive) == 3840 &&
        rig.get(Fd::HdmiTbEncPixelFormat_HdmiDeepColorEnable) == 0 && rig.get(Fd::HdmiTbEncPixelFormat_HdmiPixelEncoding) == 0);
  // DSC: deep-colour fields 0 at 10 bpc, both DSC fields.
  a.bpc = 10;
  a.dsc = AmdDisplayFrlDsc::Rgb444;
  CHECK(rig.stream.set_attributes(a) == S::Ok && rig.get(Fd::HdmiTbEncPixelFormat_HdmiDeepColorDepth) == 0 &&
        rig.get(Fd::HdmiTbEncPixelFormat_HdmiDeepColorEnable) == 0 && rig.get(Fd::HdmiTbEncPixelFormat_HdmiDscMode) == 1 &&
        rig.get(Fd::HdmiStreamEncRampFifo0_FifoDscMode) == 1);
  // Refusals that write nothing.
  rig.mmio.clear_log();
  AmdDisplayFrlStreamAttributes bad = a;
  bad.dsc = AmdDisplayFrlDsc::NativeSubsampled;   // native DSC needs 4:2:x
  CHECK(rig.stream.set_attributes(bad) == S::BadArgument);
  bad = a;
  bad.bpc = 16;
  CHECK(rig.stream.set_attributes(bad) == S::BadArgument);
  bad = a;
  bad.odm_segments = 3;
  CHECK(rig.stream.set_attributes(bad) == S::BadArgument);
  bad = a;
  bad.h_active = 1u << 15;
  CHECK(rig.stream.set_attributes(bad) == S::BadArgument);
  bad = a;
  bad.borrow_mode = 3;
  CHECK(rig.stream.set_attributes(bad) == S::BadArgument);
  bad = a;
  bad.max_packets_per_line = 32;
  CHECK(rig.stream.set_attributes(bad) == S::BadArgument);
  bad = a;
  bad.h_active = 0;
  CHECK(rig.stream.set_attributes(bad) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());

  // DCN 4.0.1's FIFO layout: UNCOMPRESSED_PIXEL_FORMAT for 4:2:0, PIXEL_ENCODING_TYPE and COMPRESSED_PIXEL_FORMAT for DSC; no ODM field.
  Rig r401(ip(4, 1, 0));
  AmdDisplayFrlStreamAttributes b;
  b.encoding = AmdDisplayPixelEncoding::YCbCr420;
  b.h_active = 7680;
  b.h_blank = 1120;
  b.odm_segments = 4;
  CHECK(r401.stream.set_attributes(b) == S::Ok);
  CHECK(r401.get(Fd::HdmiStreamEncRampFifo0_FifoUncompressedPixelFormat) == 1 && r401.get(Fd::HdmiStreamEncRampFifo0_FifoPixelEncodingType) == 0 &&
        r401.get(Fd::HdmiStreamEncRampFifo0_FifoCompressedPixelFormat) == 0);
  b.dsc = AmdDisplayFrlDsc::NativeSubsampled;
  CHECK(r401.stream.set_attributes(b) == S::Ok && r401.get(Fd::HdmiStreamEncRampFifo0_FifoPixelEncodingType) == 1 &&
        r401.get(Fd::HdmiStreamEncRampFifo0_FifoCompressedPixelFormat) == 1 && r401.get(Fd::HdmiTbEncPixelFormat_HdmiDscMode) == 2);
  b.encoding = AmdDisplayPixelEncoding::Rgb;
  b.dsc = AmdDisplayFrlDsc::Rgb444;
  CHECK(r401.stream.set_attributes(b) == S::Ok && r401.get(Fd::HdmiStreamEncRampFifo0_FifoPixelEncodingType) == 1 &&
        r401.get(Fd::HdmiStreamEncRampFifo0_FifoCompressedPixelFormat) == 0 && r401.get(Fd::HdmiStreamEncRampFifo0_FifoUncompressedPixelFormat) == 0);
}

void test_stream_blank() {
  Rig rig(ip(3, 2, 0));
  rig.set(Fd::HdmiStreamEncRampFifo0_FifoOdmCombineMode, 3);
  CHECK(rig.stream.unblank() == S::Ok);
  CHECK(rig.get(Fd::HdmiStreamEncRampFifo0_FifoEnable) == 1 && rig.get(Fd::HdmiStreamEncRampFifo0_FifoReset) == 0 &&
        rig.get(Fd::HdmiTbEncControl_HdmiTbEncEn) == 1);
  // FIFO off, reset on, reset off, encoder on, FIFO on.
  const auto fifo = rig.mmio.writes_to(rig.at(R::HdmiStreamEncRampFifo0));
  const driver::RegisterField en = rig.map.field(Fd::HdmiStreamEncRampFifo0_FifoEnable), rst = rig.map.field(Fd::HdmiStreamEncRampFifo0_FifoReset);
  CHECK(fifo.size() == 4);
  CHECK(en.take(uint32_t(fifo[0])) == 0 && rst.take(uint32_t(fifo[1])) == 1 && rst.take(uint32_t(fifo[2])) == 0 && en.take(uint32_t(fifo[3])) == 1);
  CHECK(rig.written()[3] == rig.at(R::HdmiTbEncControl));
  // Blank: FIFO off with ODM 0, encoder off, clock off.
  rig.mmio.clear_log();
  CHECK(rig.stream.blank() == S::Ok);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::HdmiStreamEncRampFifo0), rig.at(R::HdmiTbEncControl), rig.at(R::HdmiStreamEncClockControl)}));
  CHECK(rig.get(Fd::HdmiStreamEncRampFifo0_FifoEnable) == 0 && rig.get(Fd::HdmiStreamEncRampFifo0_FifoOdmCombineMode) == 0 &&
        rig.get(Fd::HdmiTbEncControl_HdmiTbEncEn) == 0 && rig.get(Fd::HdmiStreamEncClockControl_HdmiStreamEncClockEn) == 0);
  // A FIFO reset that never completes: 10 us x 1000; the encoder stays off.
  Rig stuck(ip(3, 2, 0));
  stuck.mmio.define(stuck.at(R::HdmiStreamEncRampFifo0)).on_write([](uint64_t) {});
  const uint64_t t0 = stuck.time.now_us();
  CHECK(stuck.stream.unblank() == S::Timeout && stuck.time.now_us() - t0 >= 10000 && stuck.get(Fd::HdmiTbEncControl_HdmiTbEncEn) == 0);
  // DCN 4.0.1 blank: no ODM field in the FIFO register.
  Rig r401(ip(4, 1, 0));
  CHECK(r401.stream.blank() == S::Ok);
}

void test_packets() {
  Rig rig(ip(3, 2, 0));
  uint32_t vpg = 0;
  CHECK(rig.stream.vpg_instance(&vpg) == S::Ok);
  AmdDisplayFrlPackets p;
  p.avi.valid = true;
  p.avi.header[0] = 0x82;
  p.avi.header[1] = 2;
  p.avi.header[2] = 13;
  p.avi.payload[0] = 0x5A;
  p.hf_vsif.valid = true;
  p.hf_vsif.header[0] = 0x81;
  p.vtem.valid = true;
  rig.set(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric3Send, 1);   // SPD was on, now invalid: stopped
  rig.set(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric3Cont, 1);
  CHECK(rig.stream.set_packets(p) == S::Ok);
  // Three packets loaded into slots 0, 11, 12 of the encoder's VPG.
  CHECK(rig.indices(vpg) == std::vector<uint32_t>({0 * 9, 11 * 9, 12 * 9}));
  const std::vector<uint32_t> data = rig.data_writes(vpg);
  CHECK(data.size() == 27 && data[0] == le32(p.avi.header) && data[1] == 0x5A && data[9] == 0x81);
  CHECK(rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric0Send) == 1 && rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric0Cont) == 1 &&
        rig.get(Fd::HdmiTbEncGenericPacket01Line_HdmiGeneric0Line) == 2);
  CHECK(rig.get(Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric11Send) == 1 && rig.get(Fd::HdmiTbEncGenericPacket1011Line_HdmiGeneric11Line) == 2);
  CHECK(rig.get(Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric12Send) == 1 && rig.get(Fd::HdmiTbEncGenericPacket1213Line_HdmiGeneric12Line) == 2);
  CHECK(rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric3Send) == 0 && rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric3Cont) == 0);
  CHECK(rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric1Send) == 0 && rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric4Send) == 0);
  // A VPG whose packet memory stays in conflict: Timeout before any data.
  Rig busy(ip(3, 2, 0));
  busy.set(Fd::VpgGenericStatus_VpgGenericConflictOccured, 1, vpg);
  CHECK(busy.stream.set_packets(p) == S::Timeout && busy.data_writes(vpg).empty());
}

void test_cvtem() {
  uint8_t pps[128];
  for (uint32_t i = 0; i < 128; ++i) pps[i] = uint8_t(i + 1);
  AmdDisplayFrlCvtemTiming t;
  t.h_total = 4400;
  t.h_active = 3840;
  t.h_sync_width = 88;
  t.h_front_porch = 176;
  t.slices_per_line = 4;
  t.slice_width = 960;
  t.bits_per_pixel_x16 = 192;   // 12 bpp: ceil(960 x 192 / 128) = 1440 per slice, 5760 = 0x1680
  AmdDisplayInfoPacket out[kAmdDisplayFrlCvtemPackets];
  CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, 128), t, true, out) == S::Ok);
  for (uint32_t i = 0; i < 6; ++i) CHECK(out[i].valid && out[i].header[0] == 0x7F && out[i].header[2] == i && out[i].header[3] == 0);
  CHECK(out[0].header[1] == 0x80 && out[1].header[1] == 0 && out[4].header[1] == 0 && out[5].header[1] == 0x40);
  const uint8_t* p0 = out[0].payload;
  CHECK(p0[0] == 0x86 && p0[1] == 0 && p0[2] == 1 && p0[3] == 0 && p0[4] == 2 && p0[5] == 0 && p0[6] == 136);
  for (uint32_t k = 7; k < 28; ++k) CHECK(p0[k] == k - 6);   // PPS 0..20
  for (uint32_t k = 28; k < 32; ++k) CHECK(p0[k] == 0);
  for (uint32_t k = 0; k < 28; ++k) CHECK(out[1].payload[k] == 22 + k && out[3].payload[k] == 78 + k);   // PPS 21.., 77..
  const uint8_t* p4 = out[4].payload;
  for (uint32_t k = 0; k < 23; ++k) CHECK(p4[k] == 106 + k);   // PPS 105..127
  // Hback = 4400 - 3840 - 88 - 176 = 296.
  CHECK(p4[23] == 176 && p4[24] == 0 && p4[25] == 88 && p4[26] == 0 && p4[27] == 0x28);
  const uint8_t* p5 = out[5].payload;
  CHECK(p5[0] == 0x01 && p5[1] == 0x80 && p5[2] == 0x16);
  for (uint32_t k = 3; k < 32; ++k) CHECK(p5[k] == 0);   // no leftover bytes
  CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, 128), t, false, out) == S::Ok && out[0].payload[0] == 0x06);
  // Borders count as active.
  t.h_border_left = t.h_border_right = 8;
  CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, 128), t, true, out) == S::Ok && out[4].payload[27] == 0x18);
  // Refusals: every truncated PPS, a timing beyond its total, a 16-bit overflow, zero slices.
  for (uint32_t n = 0; n < 128; ++n) CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, n), t, true, out) == S::BadArgument);
  AmdDisplayFrlCvtemTiming bad = t;
  bad.h_total = 4000;
  CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, 128), bad, true, out) == S::BadArgument);
  bad = t;
  bad.h_total = 200000;
  CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, 128), bad, true, out) == S::BadArgument);
  bad = t;
  bad.slices_per_line = 0;
  CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, 128), bad, true, out) == S::BadArgument);
  bad = t;
  bad.bits_per_pixel_x16 = 0xFFFF;
  CHECK(amd_display_frl_cvtem_packets(ConstByteView(pps, 128), bad, true, out) == S::BadArgument);

  // Through the encoder: slots 5..10 with New, then slot 5 again without; all sent on line 2.
  Rig rig(ip(3, 2, 0));
  t.h_border_left = t.h_border_right = 0;
  uint32_t vpg = 0;
  CHECK(rig.stream.vpg_instance(&vpg) == S::Ok);
  CHECK(rig.stream.set_dsc_pps(ConstByteView(pps, 128), t) == S::Ok);
  CHECK(rig.indices(vpg) == std::vector<uint32_t>({45, 54, 63, 72, 81, 90, 45}));
  const std::vector<uint32_t> data = rig.data_writes(vpg);
  CHECK(data.size() == 63);
  CHECK(data[1] == 0x00010086 && data[54 + 1] == 0x00010006 && data[54] == 0x0000807F);
  CHECK(rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric5Send) == 1 && rig.get(Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric10Send) == 1 &&
        rig.get(Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric8Cont) == 1 && rig.get(Fd::HdmiTbEncGenericPacket89Line_HdmiGeneric9Line) == 2);
  // Empty: the six slots stop.
  CHECK(rig.stream.set_dsc_pps(ConstByteView(), t) == S::Ok);
  CHECK(rig.get(Fd::HdmiTbEncGenericPacketControl0_HdmiGeneric5Send) == 0 && rig.get(Fd::HdmiTbEncGenericPacketControl1_HdmiGeneric10Cont) == 0);
  // A short PPS writes nothing.
  rig.mmio.clear_log();
  CHECK(rig.stream.set_dsc_pps(ConstByteView(pps, 100), t) == S::BadArgument && rig.mmio.writes().empty());
}

void test_metadata_and_audio() {
  Rig r401(ip(4, 1, 0));
  uint32_t dme = 0;
  CHECK(r401.stream.dme_instance(&dme) == S::Ok);
  CHECK(r401.stream.set_dynamic_metadata(true, 3, true) == S::Ok);
  CHECK(r401.get(Fd::DmeControl_MetadataHubpRequestorId, dme) == 3 && r401.get(Fd::DmeControl_MetadataStreamType, dme) == 1 &&
        r401.get(Fd::DmeControl_MetadataEngineEn, dme) == 1);
  CHECK(r401.get(Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketEnable) == 1 &&
        r401.get(Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketLine) == 2 &&
        r401.get(Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketLineReference) == 0);
  // The engine enable comes last.
  CHECK(r401.written().back() == r401.at(R::DmeControl, dme));
  r401.mmio.clear_log();
  CHECK(r401.stream.set_dynamic_metadata(false, 0, false) == S::Ok);
  CHECK(r401.written() == std::vector<uint64_t>({r401.at(R::DmeControl, dme), r401.at(R::HdmiTbEncMetadataPacketControl)}));
  CHECK(r401.get(Fd::DmeControl_MetadataEngineEn, dme) == 0 && r401.get(Fd::HdmiTbEncMetadataPacketControl_HdmiMetadataPacketEnable) == 0);
  CHECK(r401.stream.set_dynamic_metadata(true, 8, false) == S::BadArgument);
  Rig r32(ip(3, 2, 0));
  CHECK(r32.stream.set_dynamic_metadata(true, 0, false) == S::NotSupported && r32.mmio.writes().empty());

  // Audio on DCN 3.2: ACR control, N/CTS for 32/44.1/48 at 12 Gb/s, the FRL AFMT's source select.
  uint32_t afmt = 0;
  CHECK(r32.stream.afmt_instance(&afmt) == S::Ok);
  CHECK(r32.stream.set_audio(true, 3, 666667) == S::Ok);
  CHECK(r32.get(Fd::HdmiTbEncAcrPacketControl_HdmiAcrAutoSend) == 1 && r32.get(Fd::HdmiTbEncAcrPacketControl_HdmiAcrSource) == 0 &&
        r32.get(Fd::HdmiTbEncAcrPacketControl_HdmiAcrAudioPriority) == 0);
  CHECK(r32.get(Fd::HdmiTbEncAcrN_HdmiAcrN32, 32) == 3072 && r32.get(Fd::HdmiTbEncAcrCts_HdmiAcrCts32, 32) == 500000);
  CHECK(r32.get(Fd::HdmiTbEncAcrN_HdmiAcrN32, 44) == 3969 && r32.get(Fd::HdmiTbEncAcrCts_HdmiAcrCts32, 44) == 468750);
  CHECK(r32.get(Fd::HdmiTbEncAcrN_HdmiAcrN32, 48) == 4752 && r32.get(Fd::HdmiTbEncAcrCts_HdmiAcrCts32, 48) == 515625);
  CHECK(r32.get(Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, afmt) == 3);
  // The 24 Gb/s clock has a row too (Dcn60.md 14.3); an unknown clock writes nothing.
  CHECK(r32.stream.set_audio(true, 0, 1333332) == S::Ok && r32.get(Fd::HdmiTbEncAcrCts_HdmiAcrCts32, 48) == 1031250);
  r32.mmio.clear_log();
  CHECK(r32.stream.set_audio(true, 0, 594000) == S::BadArgument && r32.stream.set_audio(true, 8, 666667) == S::BadArgument);
  CHECK(r32.mmio.writes().empty());
  CHECK(r32.stream.set_audio(false, 0, 0) == S::Ok && r32.get(Fd::HdmiTbEncAcrPacketControl_HdmiAcrAutoSend) == 0);
  // DCN 4.0.1 has no HDMI_STREAM_ENC_AUDIO_CONTROL: the AFMT of the FRL block takes the source.
  uint32_t afmt401 = 0;
  CHECK(r401.stream.afmt_instance(&afmt401) == S::Ok);
  CHECK(r401.stream.set_audio(true, 2, 333334) == S::Ok && r401.get(Fd::AfmtAudioSrcControl_AfmtAudioSrcSelect, afmt401) == 2);
  CHECK(r401.get(Fd::HdmiTbEncAcrN_HdmiAcrN32, 44) == 5292 && r401.get(Fd::HdmiTbEncAcrCts_HdmiAcrCts32, 44) == 312500);
  // DCN 4.2: the encoder's own audio control with the APG clock (SEG3 set as IP discovery would).
  Rig r42(ip(4, 2, 0));
  if (!r42.map.has(R::HdmiStreamEncAudioControl)) r42.map.set_segment(3, 0x34C0);
  CHECK(r42.map.has(R::HdmiStreamEncAudioControl));
  CHECK(r42.stream.set_audio(true, 2, 333334) == S::Ok);
  CHECK(r42.get(Fd::HdmiStreamEncAudioControl_HdmiStreamEncInputMuxAudioStreamSourceSel) == 2 &&
        r42.get(Fd::HdmiStreamEncAudioControl_HdmiStreamEncApgClockEn) == 1);
  CHECK(r42.stream.set_audio(false, 0, 0) == S::Ok && r42.get(Fd::HdmiStreamEncAudioControl_HdmiStreamEncApgClockEn) == 0 &&
        r42.get(Fd::HdmiTbEncAcrPacketControl_HdmiAcrAutoSend) == 0);
}

void test_stream_clock() {
  // DCN 3.1.2: SRC_SEL 1 (DTBCLK0) and DTO_FORCE_DIS; off: SRC_SEL 0.
  Rig r31(ip(3, 1, 2));
  CHECK(amd_display_frl_set_stream_clock(r31.clock, r31.map, r31.id.version, 2, true) == S::Ok);
  CHECK(r31.get(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel) == 1 && r31.get(Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis) == 1);
  CHECK(amd_display_frl_set_stream_clock(r31.clock, r31.map, r31.id.version, 2, false) == S::Ok && r31.get(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel) == 0);
  // DCN 3.2: DTBCLK_P<otg> on DTBCLK0, then EN, SRC_SEL = OTG and DTO_FORCE_DIS in one write.
  Rig r32(ip(3, 2, 0));
  CHECK(amd_display_frl_set_stream_clock(r32.clock, r32.map, r32.id.version, 2, true) == S::Ok);
  CHECK(r32.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 1 && r32.get(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel) == 2 &&
        r32.get(Fd::HdmistreamclkCntl_Hdmistreamclk0DtoForceDis) == 1);
  CHECK(r32.written().front() == r32.at(R::DtbclkPCntl) && r32.mmio.writes_to(r32.at(R::HdmistreamclkCntl)).size() == 1);
  CHECK(amd_display_frl_set_stream_clock(r32.clock, r32.map, r32.id.version, 2, false) == S::Ok && r32.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 0);
  // DCN 4.0.1: no DTO_FORCE_DIS.
  Rig r401(ip(4, 1, 0));
  CHECK(amd_display_frl_set_stream_clock(r401.clock, r401.map, r401.id.version, 1, true) == S::Ok &&
        r401.get(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel) == 1 && r401.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 1);
  CHECK(amd_display_frl_set_stream_clock(r401.clock, r401.map, r401.id.version, 8, true) == S::BadArgument);
  // DCN 3.0: no step.
  Rig r30(ip(3, 0, 0));
  CHECK(amd_display_frl_set_stream_clock(r30.clock, r30.map, r30.id.version, 0, true) == S::NotSupported && r30.mmio.writes().empty());
}

// --- Training ---------------------------------------------------------------------------------------------------------------------

void test_training() {
  // Rate 6 (12 Gb/s x 4): patterns for lanes 1,2,4,5, then an FFE change, then success.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0x21, 0x54}, {0xEE, 0xEE}, {0x00, 0x00}});
    rig.sink.set(0x35, 0x02);   // pre-shoot only
    AmdDisplayFrlOutcome outcome = O::Abort;
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Trained);
    CHECK(rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane0TrainingPattern) == 0 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane1TrainingPattern) == 1 &&
          rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane2TrainingPattern) == 3 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane3TrainingPattern) == 4 &&
          rig.get(Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable) == 1);
    CHECK(rig.phy.presets() == std::vector<uint8_t>({0x40, 0x41}) && rig.trainer.ffe_level() == 1 && rig.trainer.max_ffe() == 3);
    CHECK(rig.phy.calls[0].clock_10khz == 66666);
    CHECK(rig.sink.writes_to(0x31) == std::vector<uint8_t>({0x36}));   // rate 6 | max FFE 3 << 4; 0x31 was 0 already
    CHECK(rig.sink.writes_to(0x02) == std::vector<uint8_t>({1}));
    CHECK(rig.sink.writes_to(0x10).size() == 4);   // FLT_UPDATE cleared before the loop and after each of the three requests
    CHECK(!rig.trainer.test_mode());
  }
  // FFE wrap at a lowered limit; a sink at rate 7 gets max FFE 7 (limit 1 lowers it to 1).
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(7, {{0xEE, 0xEE}, {0xE0, 0x00}, {0x0E, 0x00}, {0x00, 0x00}});
    rig.sink.set(0x31, 0x23);   // a rate left from before: written 0 first
    AmdDisplayFrlTrainingOptions options;
    options.ffe_limit = 1;
    AmdDisplayFrlOutcome outcome = O::Abort;
    CHECK(rig.trainer.attempt(rig.phy_link(7), 7, options, &outcome) == S::Ok && outcome == O::Trained);
    CHECK(rig.phy.presets() == std::vector<uint8_t>({0, 1, 0, 1}));
    CHECK(rig.sink.writes_to(0x31) == std::vector<uint8_t>({0x00, 0x17}));
  }
  // FFE limit 0: a 0xE request drops the rate. 0xF drops it too.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(5, {{0x1E, 0x11}});
    AmdDisplayFrlTrainingOptions options;
    options.ffe_limit = 0;
    AmdDisplayFrlOutcome outcome = O::Abort;
    CHECK(rig.trainer.attempt(rig.phy_link(5), 5, options, &outcome) == S::Ok && outcome == O::DropRate);
    Rig rig2(ip(3, 2, 0));
    rig2.sink.script(5, {{0x11, 0xF1}});
    CHECK(rig2.trainer.attempt(rig2.phy_link(5), 5, {}, &outcome) == S::Ok && outcome == O::DropRate);
    CHECK(rig2.mmio.writes_to(rig2.at(R::HdmiFrlEncConfig)).empty());   // no patterns for a dropped rate
  }
  // A lane asking 3: keep going without patterns.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(4, {{0x31, 0x11}, {0x00, 0x00}});
    AmdDisplayFrlOutcome outcome = O::Abort;
    CHECK(rig.trainer.attempt(rig.phy_link(4), 4, {}, &outcome) == S::Ok && outcome == O::Trained);
    CHECK(rig.mmio.writes_to(rig.at(R::HdmiFrlEncConfig)).empty());
  }
  // 3 lanes (rate 2): lane 3's request is ignored.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(2, {{0x21, 0xF4}, {0x00, 0xF0}});
    AmdDisplayFrlOutcome outcome = O::Abort;
    CHECK(rig.trainer.attempt(rig.phy_link(2), 2, {}, &outcome) == S::Ok && outcome == O::Trained);
    // Lane 3's 0xF neither drops the rate nor gets a pattern.
    CHECK(rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane0TrainingPattern) == 0 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane1TrainingPattern) == 1 &&
          rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane2TrainingPattern) == 3 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkLane3TrainingPattern) == 0);
    // A link whose lanes do not match the rate.
    CHECK(rig.trainer.attempt(rig.phy_link(3), 2, {}, &outcome) == S::BadArgument);
    CHECK(rig.trainer.attempt(rig.phy_link(2), 0, {}, &outcome) == S::BadArgument);
  }
  // Timeouts: 220 ms below 16 Gb/s, 320 ms from 16 Gb/s, 0x31 = 0 afterwards.
  {
    Rig rig(ip(3, 2, 0));
    AmdDisplayFrlOutcome outcome = O::Abort;
    uint64_t t0 = rig.time.now_us();
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Timeout);
    uint64_t took = rig.time.now_us() - t0;
    CHECK(took >= 220000 && took < 230000);
    CHECK(rig.sink.writes_to(0x31).back() == 0);
    t0 = rig.time.now_us();
    CHECK(rig.trainer.attempt(rig.phy_link(8), 8, {}, &outcome) == S::Ok && outcome == O::Timeout);
    took = rig.time.now_us() - t0;
    CHECK(took >= 320000 && took < 330000);
  }
  // Slow sink steps count against the limit: 100 ms per step, three steps fit 220 ms, four do not.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.step_delay_us = 100000;
    rig.sink.script(6, {{0x11, 0x11}, {0x22, 0x22}, {0x00, 0x00}});
    AmdDisplayFrlOutcome outcome = O::Abort;
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Trained);
    Rig slow(ip(3, 2, 0));
    slow.sink.step_delay_us = 100000;
    slow.sink.script(6, {{0x11, 0x11}, {0x22, 0x22}, {0x33, 0x33}, {0x00, 0x00}});
    CHECK(slow.trainer.attempt(slow.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Timeout);
  }
  // FLT_READY late: waited for; never: the attempt goes on after 220 ms.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.ready_after_us = 50000;
    rig.sink.script(6, {{0x00, 0x00}});
    AmdDisplayFrlOutcome outcome = O::Abort;
    const uint64_t t0 = rig.time.now_us();
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Trained);
    CHECK(rig.time.now_us() - t0 >= 50000 && rig.time.now_us() - t0 < 60000);
    Rig never(ip(3, 2, 0));
    never.sink.ready_after_us = 10000000;
    never.sink.script(6, {{0x00, 0x00}});
    const uint64_t t1 = never.time.now_us();
    CHECK(never.trainer.attempt(never.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Trained);
    CHECK(never.time.now_us() - t1 >= 220000);
  }
  // No FRL at the sink: nothing written to 0x31 or 0x02.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.set(0x01, 0);
    AmdDisplayFrlOutcome outcome = O::Abort;
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::NoFrl);
    CHECK(rig.sink.writes().empty() && rig.phy.calls.empty());
  }
  // The test mode: FLT_NO_TIMEOUT with the test flag runs without the 220 ms limit, up to the given bound.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.set(0x35, 0x20);
    AmdDisplayFrlTrainingOptions options;
    options.no_timeout_test = true;
    options.test_limit_us = 1000000;
    AmdDisplayFrlOutcome outcome = O::Abort;
    const uint64_t t0 = rig.time.now_us();
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, options, &outcome) == S::Ok && outcome == O::Timeout && rig.trainer.test_mode());
    CHECK(rig.time.now_us() - t0 >= 1000000);
    // Without the flag the same request is not the test mode.
    Rig plain(ip(3, 2, 0));
    plain.sink.set(0x35, 0x20);
    CHECK(plain.trainer.attempt(plain.phy_link(6), 6, {}, &outcome) == S::Ok && !plain.trainer.test_mode());
  }
  // I2C failures at every point and a PHY failure: Abort.
  for (uint32_t n = 1; n <= 12; ++n) {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0x21, 0x54}, {0x00, 0x00}});
    rig.sink.fail_from(n);
    AmdDisplayFrlOutcome outcome = O::Trained;
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Abort);
  }
  {
    Rig rig(ip(3, 2, 0));
    rig.phy.fail_ffe = true;
    rig.sink.script(6, {{0x00, 0x00}});
    AmdDisplayFrlOutcome outcome = O::Trained;
    CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Abort);
  }
}

void test_hpd_rx() {
  Rig rig(ip(3, 2, 0));
  rig.sink.script(6, {{0x00, 0x00}});
  AmdDisplayFrlOutcome outcome = O::Abort;
  CHECK(rig.trainer.attempt(rig.phy_link(6), 6, {}, &outcome) == S::Ok && outcome == O::Trained);
  // FRL_START, SOURCE_TEST_UPDATE and an FFE-only FLT_UPDATE at once.
  rig.sink.set(0x10, 0x10 | 0x08 | 0x20);
  rig.sink.set(0x35, 0x04);
  rig.sink.set(0x41, 0xE0);
  rig.sink.set(0x42, 0x00);
  AmdDisplayFrlHpdRx rx;
  CHECK(rig.trainer.service_hpd_rx(rig.phy_link(6), 6, &rx) == S::Ok);
  CHECK(rx.frl_start && rx.source_test_update && rx.source_test == 0x04 && rx.flt_update && rx.ffe_adjusted && !rx.retrain);
  CHECK(rig.sink.get(0x10) == 0 && rig.trainer.ffe_level() == 1 && rig.phy.presets().back() == 0x01);
  // A pattern request: retrain.
  rig.sink.set(0x10, 0x20);
  rig.sink.set(0x41, 0x11);
  CHECK(rig.trainer.service_hpd_rx(rig.phy_link(6), 6, &rx) == S::Ok && rx.retrain && !rx.ffe_adjusted && !rx.frl_start);
  // Lanes all 0: nothing to do.
  rig.sink.set(0x10, 0x20);
  rig.sink.set(0x41, 0x00);
  CHECK(rig.trainer.service_hpd_rx(rig.phy_link(6), 6, &rx) == S::Ok && rx.flt_update && !rx.retrain);
  // Nothing set: nothing written.
  const size_t writes = rig.sink.writes().size();
  CHECK(rig.trainer.service_hpd_rx(rig.phy_link(6), 6, &rx) == S::Ok && !rx.flt_update && rig.sink.writes().size() == writes);
  rig.sink.fail_from(rig.sink.transfers() + 1);
  CHECK(rig.trainer.service_hpd_rx(rig.phy_link(6), 6, &rx) == S::Failed);
  CHECK(rig.trainer.service_hpd_rx(rig.phy_link(6), 10, &rx) == S::BadArgument &&
        rig.trainer.service_hpd_rx(rig.phy_link(2), 6, &rx) == S::BadArgument);
}

// --- Link bring-up ------------------------------------------------------------------------------------------------------------------

AmdDisplayFrlLinkConfig config_for(uint32_t rate, uint32_t otg) {
  AmdDisplayFrlLinkConfig c;
  c.phy.transmitter = 2;
  c.phy.hpo_engine = 0;
  c.rate = rate;
  c.otg = otg;
  c.pixel_clock_100hz = 5940000;
  c.bpc = 8;
  c.dprefclk_khz = 600000;
  c.dtbclk.pixel_khz = 594000;
  c.dtbclk.dtbclk_khz = 600000;
  return c;
}

void test_link_bring_up() {
  // DCN 3.2, rate 6 on the first attempt: PHY, encoder, training, clocks, output, FRL start, HDMISTREAMCLK.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0x00, 0x00}});
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkConfig c = config_for(6, 1);
    c.rc_compress_disable = true;
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(c, &result) == S::Ok);
    CHECK(result.outcome == O::Trained && result.rate == 6 && result.attempts == 1 && result.frl_start_seen);
    CHECK(rig.phy.calls.size() == 2 && rig.phy.calls[0].kind == 'e' && rig.phy.calls[0].link.lanes == 4 &&
          rig.phy.calls[0].link.character_khz == 666667 && rig.phy.calls[0].link.transmitter == 2);
    CHECK(rig.get(Fd::HdmiLinkEncControl_HdmiLinkEncEnable) == 1 && rig.get(Fd::HdmiFrlEncConfig_HdmiLinkTrainingEnable) == 0 &&
          rig.get(Fd::HdmiFrlEncConfig2_HdmiLinkRcCompressDisable) == 1);
    // Step 4: the DTBCLK DTO at pixel / 4 with the source select 2.
    CHECK(rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 1) == 1 && rig.get(Fd::OtgPixelRateCntl_Pipe0DtoSrcSel, 1) == 2);
    CHECK(rig.mmio.peek(rig.at(R::DtbclkDtoPhase, 1)) == 148500000 && rig.mmio.peek(rig.at(R::DtbclkDtoModulo, 1)) == 600000000);
    // Step 6: FRL_START cleared. Step 7: HDMISTREAMCLK on OTG 1.
    CHECK(rig.sink.writes_to(0x10).back() == 0x10 && rig.sink.get(0x10) == 0);
    CHECK(rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 1 && rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0SrcSel) == 1);
    // The output is turned on after the clocks and before HDMISTREAMCLK.
    const std::vector<uint64_t> order = rig.written();
    size_t clock_at = 0, output_at = 0, stream_at = 0;
    for (size_t i = 0; i < order.size(); ++i) {
      if (order[i] == rig.at(R::DtbclkDtoPhase, 1)) clock_at = i;
      if (order[i] == rig.at(R::HdmiFrlEncConfig2)) output_at = i;
      if (order[i] == rig.at(R::HdmistreamclkCntl)) stream_at = i;
    }
    CHECK(clock_at < output_at && output_at < stream_at);
    // Disable: HDMISTREAMCLK off, the link encoder off, the PHY off.
    CHECK(link.disable(rig.phy_link(6), 1) == S::Ok);
    CHECK(rig.get(Fd::HdmistreamclkCntl_Hdmistreamclk0En) == 0 && rig.get(Fd::HdmiLinkEncControl_HdmiLinkEncEnable) == 0 &&
          rig.phy.calls.back().kind == 'd');
  }
  // Fallback: 12 Gb/s refused, 10 Gb/s trains; the link goes off between the attempts and 200 ms pass.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0xFF, 0xFF}});
    rig.sink.script(5, {{0x00, 0x00}});
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(6, 0), &result) == S::Ok && result.outcome == O::Trained && result.rate == 5 && result.attempts == 2);
    std::vector<char> kinds;
    for (const auto& call : rig.phy.calls)
      if (call.kind != 'f') kinds.push_back(call.kind);
    CHECK(kinds == std::vector<char>({'e', 'd', 'e'}));
    CHECK(rig.phy.calls.back().link.character_khz == 555555);
    CHECK(rig.time.total_delay_us() >= 200000);
  }
  // Every attempt fails: rates 2, 1, then nothing left; DropRate, Failed, the link off.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(2, {{0xFF, 0xFF}});
    rig.sink.script(1, {{0xFF, 0xFF}});
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(2, 0), &result) == S::Failed && result.outcome == O::DropRate && result.attempts == 2 && result.rate == 1);
    CHECK(rig.phy.calls.back().kind == 'd' && rig.phy.calls[0].link.lanes == 3);
  }
  // Timeouts use up the attempts: 3 attempts at rates 4, 3, 2.
  {
    Rig rig(ip(3, 2, 0));
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(4, 0), &result) == S::Failed && result.outcome == O::Timeout && result.attempts == 3 && result.rate == 2);
  }
  // No FRL: Ok with NoFrl, the link off again, no clocks programmed.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.set(0x01, 0);
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(6, 0), &result) == S::Ok && result.outcome == O::NoFrl && result.attempts == 1);
    CHECK(rig.phy.calls.back().kind == 'd' && rig.get(Fd::HdmiLinkEncControl_HdmiLinkEncEnable) == 0);
    CHECK(rig.mmio.writes_to(rig.at(R::DtbclkDtoPhase, 0)).empty());
  }
  // The PHY refuses: Failed (Abort) before any register write.
  {
    Rig rig(ip(3, 2, 0));
    rig.phy.fail_enable = true;
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(6, 0), &result) == S::Failed && result.outcome == O::Abort && rig.mmio.writes().empty());
    CHECK(link.enable(config_for(0, 0), &result) == S::BadArgument && link.enable(config_for(10, 0), &result) == S::BadArgument);
  }
  // FRL start: FLT_UPDATE instead ends the wait; no flag at all: 100 polls of 2 ms and on; FLT_NO_TIMEOUT skips the wait.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0x00, 0x00}});
    rig.sink.flt_update_after_training = true;
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(6, 0), &result) == S::Ok && !result.frl_start_seen && rig.sink.get(0x10) == 0);
  }
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0x00, 0x00}});
    rig.sink.frl_start = false;
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    const uint64_t t0 = rig.time.now_us();
    CHECK(link.enable(config_for(6, 0), &result) == S::Ok && result.outcome == O::Trained && !result.frl_start_seen);
    CHECK(rig.time.now_us() - t0 >= 200000);
  }
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0x00, 0x00}});
    rig.sink.set(0x35, 0x20);
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(6, 0), &result) == S::Ok && !result.frl_start_seen);
    // No poll of 0x10 after training: FRL_START is left for the HPD RX handling (never written back as a clear).
    const std::vector<uint8_t> clears = rig.sink.writes_to(0x10);
    CHECK(std::find(clears.begin(), clears.end(), uint8_t(0x10)) == clears.end());
  }
  // An I2C failure during the FRL start wait: Failed, the link off.
  {
    Rig rig(ip(3, 2, 0));
    rig.sink.script(6, {{0x00, 0x00}});
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult probe;
    CHECK(link.enable(config_for(6, 0), &probe) == S::Ok);
    const uint32_t needed = rig.sink.transfers();
    Rig rig2(ip(3, 2, 0));
    rig2.sink.script(6, {{0x00, 0x00}});
    rig2.sink.fail_from(needed - 1);   // the FRL_START clear
    AmdDisplayFrlLink link2(rig2.link, rig2.trainer, rig2.phy, rig2.clock, rig2.map, rig2.sink, rig2.time, rig2.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link2.enable(config_for(6, 0), &result) == S::Failed && result.outcome == O::Abort && rig2.phy.calls.back().kind == 'd');
  }
  // DCN 3.0: the DP DTO for the stream's clock, no HDMISTREAMCLK.
  {
    Rig rig(ip(3, 0, 0));
    rig.sink.script(6, {{0x00, 0x00}});
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(6, 0), &result) == S::Ok && result.outcome == O::Trained);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DpDto0Enable, 0) == 1 && !rig.map.has(R::HdmistreamclkCntl));
  }
  // DCN 3.0.1 has no FRL engine.
  {
    Rig rig(ip(3, 0, 1));
    AmdDisplayFrlLink link(rig.link, rig.trainer, rig.phy, rig.clock, rig.map, rig.sink, rig.time, rig.id.version);
    AmdDisplayFrlLinkResult result;
    CHECK(link.enable(config_for(6, 0), &result) == S::NotSupported && rig.phy.calls.empty());
  }
}

}  // namespace

int main() {
  test_tables();
  test_rates();
  test_placement();
  test_link_encoder();
  test_stream_enable();
  test_stream_attributes();
  test_stream_blank();
  test_packets();
  test_cvtem();
  test_metadata_and_audio();
  test_stream_clock();
  test_training();
  test_hpd_rx();
  test_link_bring_up();
  if (g_failed) {
    printf("AmdDisplayHpoFrlTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayHpoFrlTest: all passed\n");
  return 0;
}
