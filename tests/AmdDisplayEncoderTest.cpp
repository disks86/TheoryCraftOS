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

// The DIO link encoder (DIG back end and DP PHY layer, DisplayCore.md 12.8) and stream encoder (DIG front end, 12.9: MSA, M/N, MST
// rate, DP blank/unblank per generation, HDMI/DVI, SCDC, AFMT and VPG generic packets, HDMI and DP packet slots, PPS) against register
// models of DCN 1.0, 2.0, 3.0, 3.1.4, 3.2 and 3.5; and AmdDisplayDpSource driving the existing 8b/10b trainer against a fake sink.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayLinkEncoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayStreamEncoder.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;

AmdDisplayIdentity ip(uint8_t major, uint8_t minor, uint8_t revision) { return amd_display_identify_by_ip(major, minor, revision, 0, 0, 0); }

struct Rig {
  RegisterModel mmio{"dcn", 0x1000000};
  FakeDriverTime time;
  AmdDisplayRegisterMap map;
  AmdDisplayLinkEncoder link;
  AmdDisplayStreamEncoder stream;
  explicit Rig(AmdDisplayIdentity id)
      : map(mmio, amd_display_register_table(id.version), amd_display_default_segments(id)), link(map, time, id.version), stream(map, time, id.version) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), map.field(f).place(v), map.field(f).mask()); }
  bool has(Fd f) const { return map.has_field(f); }
  // The registers written, in order, from the log (offsets only).
  std::vector<uint64_t> written() const {
    std::vector<uint64_t> out;
    for (const auto& w : mmio.writes()) out.push_back(w.offset);
    return out;
  }
};

// --- Link encoder -------------------------------------------------------------------------------------------------------------------

void test_back_end() {
  Rig rig(ip(2, 0, 0));
  CHECK(rig.link.supported());
  CHECK(rig.link.set_back_end(2, AmdDisplayDigMode::TmdsHdmi, 3, 1u << 2) == S::Ok);
  CHECK(rig.get(Fd::DigBeCntl_DigMode, 2) == 3 && rig.get(Fd::DigBeCntl_DigHpdSelect, 2) == 3 && rig.get(Fd::DigBeCntl_DigFeSourceSelect, 2) == 4);
  CHECK(rig.link.set_enabled(2, true) == S::Ok && rig.get(Fd::DigBeEnCntl_DigEnable, 2) == 1);
  bool on = false;
  AmdDisplayDigMode mode = AmdDisplayDigMode::DpSst;
  CHECK(rig.link.read_back(2, &on, &mode) == S::Ok && on && mode == AmdDisplayDigMode::TmdsHdmi);
  // Code 1 reads back as LVDS (the same codes as the write), never as DP.
  rig.set(Fd::DigBeCntl_DigMode, 1, 2);
  CHECK(rig.link.read_back(2, &on, &mode) == S::Ok && mode == AmdDisplayDigMode::Lvds);
  rig.set(Fd::DigBeCntl_DigMode, 5, 2);
  CHECK(rig.link.read_back(2, &on, &mode) == S::Ok && mode == AmdDisplayDigMode::DpMst);
  rig.set(Fd::DigBeCntl_DigMode, 4, 2);
  CHECK(rig.link.read_back(2, &on, &mode) == S::BadArgument);
  // Refusals: no front end, an HPD line beyond the field, an instance the version does not have.
  rig.mmio.clear_log();
  CHECK(rig.link.set_back_end(0, AmdDisplayDigMode::DpSst, 0, 0) == S::BadArgument);
  CHECK(rig.link.set_back_end(0, AmdDisplayDigMode::DpSst, 8, 1) == S::BadArgument);
  CHECK(rig.link.set_back_end(9, AmdDisplayDigMode::DpSst, 0, 1) == S::MissingRegister);
  CHECK(rig.mmio.writes().empty());
  AmdDisplayDigMode decoded{};
  CHECK(amd_display_decode_dig_mode(0, &decoded) && decoded == AmdDisplayDigMode::DpSst);
  CHECK(!amd_display_decode_dig_mode(7, &decoded));

  // DCN 3.5 moved the back end (DIG_BE_CLK_CNTL): not supported, nothing written.
  Rig r35(ip(3, 5, 0));
  CHECK(!r35.link.supported());
  CHECK(r35.link.set_back_end(0, AmdDisplayDigMode::DpSst, 0, 1) == S::NotSupported);
  CHECK(r35.link.set_enabled(0, true) == S::NotSupported);
  CHECK(r35.link.set_tmds_clock_pattern(0) == S::NotSupported);
  CHECK(r35.mmio.writes().empty());
}

void test_training_pattern() {
  Rig rig(ip(1, 0, 0));
  rig.set(Fd::DpLinkCntl_DpLinkTrainingComplete, 1, 1);
  rig.set(Fd::DpDphyCntl_DphyBypass, 1, 1);
  rig.set(Fd::DpDphyPrbsCntl_DphyPrbsEn, 1, 1);
  CHECK(rig.link.set_training_pattern(1, AmdDisplayTrainingPattern::Tps3) == S::Ok);
  // The whole pattern register first, then complete = 0, bypass = 0, PRBS off: exactly four writes in that order.
  const std::vector<uint64_t> expected = {rig.at(R::DpDphyTrainingPatternSel, 1), rig.at(R::DpLinkCntl, 1), rig.at(R::DpDphyCntl, 1),
                                          rig.at(R::DpDphyPrbsCntl, 1)};
  CHECK(rig.written() == expected);
  CHECK(rig.mmio.writes().front().value == 2);
  CHECK(rig.get(Fd::DpLinkCntl_DpLinkTrainingComplete, 1) == 0 && rig.get(Fd::DpDphyCntl_DphyBypass, 1) == 0 && rig.get(Fd::DpDphyPrbsCntl_DphyPrbsEn, 1) == 0);
  CHECK(rig.link.complete_training(1) == S::Ok && rig.get(Fd::DpLinkCntl_DpLinkTrainingComplete, 1) == 1);
  CHECK(rig.link.set_training_pattern(7, AmdDisplayTrainingPattern::Tps1) == S::MissingRegister);
}

void test_compliance() {
  Rig rig(ip(3, 0, 0));
  CHECK(rig.link.set_compliance_pattern(0, AmdDisplayCompliancePattern::D10_2) == S::Ok);
  const uint32_t three = 0x2AAu | 0x2AAu << 10 | 0x2AAu << 20;
  CHECK(rig.mmio.peek(rig.at(R::DpDphySym0)) == three && rig.mmio.peek(rig.at(R::DpDphySym1)) == three);
  CHECK(rig.mmio.peek(rig.at(R::DpDphySym2)) == (0x2AAu | 0x2AAu << 10));
  CHECK(rig.get(Fd::DpDphyCntl_DphyAtestSelLane0) == 1 && rig.get(Fd::DpDphyCntl_DphyAtestSelLane3) == 1);
  CHECK(rig.get(Fd::DpDphyCntl_DphyBypass) == 1 && rig.get(Fd::DpDphyPrbsCntl_DphyPrbsEn) == 0);
  // Bypass goes off first and on last.
  const auto dphy = rig.mmio.writes_to(rig.at(R::DpDphyCntl));
  CHECK(dphy.size() == 3 && (dphy.front() & rig.map.field(Fd::DpDphyCntl_DphyBypass).mask()) == 0);
  CHECK(rig.mmio.writes().back().offset == rig.at(R::DpDphyCntl));

  CHECK(rig.link.set_compliance_pattern(0, AmdDisplayCompliancePattern::Prbs23) == S::Ok);
  CHECK(rig.get(Fd::DpDphyPrbsCntl_DphyPrbsSel) == 1 && rig.get(Fd::DpDphyPrbsCntl_DphyPrbsEn) == 1);
  CHECK(rig.get(Fd::DpDphyCntl_DphyAtestSelLane0) == 0 && rig.get(Fd::DpDphyCntl_DphyBypass) == 1);
  CHECK(rig.link.set_compliance_pattern(0, AmdDisplayCompliancePattern::Prbs7) == S::Ok && rig.get(Fd::DpDphyPrbsCntl_DphyPrbsSel) == 0);
  CHECK(rig.link.set_compliance_pattern(0, AmdDisplayCompliancePattern(9)) == S::BadArgument);
  CHECK(rig.link.clear_compliance_pattern(0) == S::Ok);
  CHECK(rig.get(Fd::DpDphyCntl_DphyBypass) == 0 && rig.get(Fd::DpDphyPrbsCntl_DphyPrbsEn) == 0 && rig.get(Fd::DpDphyCntl_DphyAtestSelLane2) == 0);
}

void test_configure_and_psr() {
  // DCN 2.0's companion has no DP_CONFIG or DP_DPHY_INTERNAL_CTRL: refused with nothing written.
  Rig r20(ip(2, 0, 0));
  CHECK(r20.link.configure_dp(1, AmdDisplayDpPanelMode::Edp, 4) == S::MissingRegister && r20.mmio.writes().empty());
  Rig rig(ip(3, 0, 0));
  CHECK(rig.link.configure_dp(1, AmdDisplayDpPanelMode::Special, 4) == S::Ok);
  CHECK(rig.mmio.peek(rig.at(R::DpDphyInternalCtrl, 1)) == 0x11);
  CHECK(rig.get(Fd::DpConfig_DpUdiLanes, 1) == 3 && rig.get(Fd::DpDphyScramCntl_DphyScramblerAdvance, 1) == 1);
  CHECK(rig.link.configure_dp(1, AmdDisplayDpPanelMode::Edp, 2) == S::Ok && rig.mmio.peek(rig.at(R::DpDphyInternalCtrl, 1)) == 0x1);
  CHECK(rig.get(Fd::DpConfig_DpUdiLanes, 1) == 1);
  CHECK(rig.link.configure_dp(1, AmdDisplayDpPanelMode::Default, 1) == S::Ok && rig.mmio.peek(rig.at(R::DpDphyInternalCtrl, 1)) == 0);
  CHECK(rig.link.configure_dp(1, AmdDisplayDpPanelMode::Default, 3) == S::BadArgument);
  CHECK(rig.link.set_psr_support(1, true, 7, true) == S::Ok);
  CHECK(rig.get(Fd::DpDphyFastTraining_DphyRxFastTrainingCapable, 1) == 1 && rig.get(Fd::DpDphyBsSrSwapCntl_DphyLoadBsCount, 1) == 5);
  CHECK(rig.get(Fd::DpSecCntl1_DpSecGsp0LineNum, 1) == 7 && rig.get(Fd::DpSecCntl1_DpSecGsp0Priority, 1) == 1);
  CHECK(rig.link.set_psr_support(1, false, 0x10000, false) == S::BadArgument);
  CHECK(rig.link.set_tmds_clock_pattern(1) == S::Ok && rig.get(Fd::DigClockPattern_DigClockPattern, 1) == 0x1F);
}

void test_mst_slots() {
  Rig rig(ip(3, 0, 0));
  const AmdDisplayMstSlots two[] = {{1, 20}, {3, 30}};
  rig.time.at(25, [&] { rig.set(Fd::DpMseSatUpdate_DpMseSatUpdate, 0); });
  rig.set(Fd::DpMseSatUpdate_DpMse16MtpKeepout, 1);
  rig.time.at(45, [&] { rig.set(Fd::DpMseSatUpdate_DpMse16MtpKeepout, 0); });
  CHECK(rig.link.set_mst_slots(0, ArrayView<const AmdDisplayMstSlots>(two)) == S::Ok);
  CHECK(rig.get(Fd::DpMseSat0_DpMseSatSrc0) == 1 && rig.get(Fd::DpMseSat0_DpMseSatSlotCount0) == 20);
  CHECK(rig.get(Fd::DpMseSat0_DpMseSatSrc1) == 3 && rig.get(Fd::DpMseSat0_DpMseSatSlotCount1) == 30);
  CHECK(rig.get(Fd::DpMseSat1_DpMseSatSlotCount2) == 0 && rig.get(Fd::DpMseSat1_DpMseSatSlotCount3) == 0);
  // Both bits had to clear: the keep-out cleared last, at 45 us.
  CHECK(rig.time.total_delay_us() >= 45 && rig.time.total_delay_us() <= 60);
  // The update bit stays set: Timeout after 50 polls of 10 us.
  FakeDriverTime& t = rig.time;
  const uint64_t before = t.total_delay_us();
  rig.mmio.define(rig.at(R::DpMseSatUpdate)).on_write([&](uint64_t) {});
  CHECK(rig.link.set_mst_slots(0, ArrayView<const AmdDisplayMstSlots>(two)) == S::Timeout);
  CHECK(t.total_delay_us() - before == 500);
  // Too many streams, too many slots, a source beyond the field.
  const AmdDisplayMstSlots five[] = {{0, 1}, {1, 1}, {2, 1}, {3, 1}, {4, 1}};
  const AmdDisplayMstSlots full[] = {{0, 40}, {1, 24}};
  const AmdDisplayMstSlots wide[] = {{8, 1}};
  rig.mmio.clear_log();
  CHECK(rig.link.set_mst_slots(0, ArrayView<const AmdDisplayMstSlots>(five)) == S::BadArgument);
  CHECK(rig.link.set_mst_slots(0, ArrayView<const AmdDisplayMstSlots>(full)) == S::BadArgument);
  CHECK(rig.link.set_mst_slots(0, ArrayView<const AmdDisplayMstSlots>(wide)) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());
  // No streams: the table is cleared.
  rig.set(Fd::DpMseSatUpdate_DpMseSatUpdate, 0);
  rig.mmio.define(rig.at(R::DpMseSatUpdate)).on_write([&](uint64_t) { rig.set(Fd::DpMseSatUpdate_DpMseSatUpdate, 0); });
  CHECK(rig.link.set_mst_slots(0, ArrayView<const AmdDisplayMstSlots>()) == S::Ok);
  CHECK(rig.get(Fd::DpMseSat0_DpMseSatSlotCount0) == 0 && rig.get(Fd::DpMseSat0_DpMseSatSlotCount1) == 0);
}

// A sink's DPCD: writes are kept; the link status reports the clock recovered once the source drives voltage swing 1 or more with TPS1,
// and the channel equalised with TPS2/3 (asking for swing 1 until then).
class FakeSink final : public IDpcdAux {
 public:
  uint8_t dpcd[0x1000] = {};
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes;
  bool fail_writes = false;
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (address == 0x200) {
      const uint8_t pattern = dpcd[0x102] & 3;
      const uint8_t swing = dpcd[0x103] & 3;
      uint8_t lane = 0;
      if (pattern == 1 && swing >= 1) lane = 0x1;
      if ((pattern == 2 || pattern == 3) && swing >= 1) lane = 0x7;
      dpcd[0x202] = dpcd[0x203] = uint8_t(lane | lane << 4);
      dpcd[0x204] = lane == 0x7 ? 1 : 0;
      dpcd[0x206] = dpcd[0x207] = 0x11;   // swing 1 on every lane
    }
    if (address + out.size() > sizeof dpcd) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail_writes || address + data.size() > sizeof dpcd) return false;
    writes.push_back({address, std::vector<uint8_t>(data.data(), data.data() + data.size())});
    for (uint64_t i = 0; i < data.size(); ++i) dpcd[address + i] = data[i];
    return true;
  }
};

class FakeTransmitter final : public IAmdDisplayTransmitter {
 public:
  std::vector<std::vector<uint8_t>> calls;
  bool fail = false;
  bool set_voltage_and_preemphasis(ConstByteView lane_set, ConstByteView post_cursor2) override {
    if (fail) return false;
    calls.push_back(std::vector<uint8_t>(lane_set.data(), lane_set.data() + lane_set.size()));
    return post_cursor2.size() == 0;
  }
};

void test_fec() {
  Rig r1(ip(1, 0, 0));
  FakeSink sink;
  CHECK(r1.link.fec_prepare(0, sink) == S::NotSupported && sink.writes.empty());
  CHECK(r1.link.fec_enable(0) == S::NotSupported);

  Rig rig(ip(2, 0, 0));
  CHECK(rig.link.fec_prepare(1, sink) == S::Ok);
  CHECK(sink.writes.size() == 1 && sink.writes[0].first == 0x120 && sink.writes[0].second[0] == 1);
  CHECK(rig.get(Fd::DpDphyCntl_DphyFecReadyShadow, 1) == 1);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.link.fec_enable(1) == S::Ok && rig.get(Fd::DpDphyCntl_DphyFecEn, 1) == 1);
  CHECK(rig.time.total_delay_us() - before >= 7);
  bool active = true;
  CHECK(rig.link.fec_active(1, &active) == S::Ok && !active);
  rig.set(Fd::DpDphyCntl_DphyFecActiveStatus, 1, 1);
  CHECK(rig.link.fec_active(1, &active) == S::Ok && active);
  CHECK(rig.link.fec_disable(1, &sink) == S::Ok);
  CHECK(rig.get(Fd::DpDphyCntl_DphyFecEn, 1) == 0 && rig.get(Fd::DpDphyCntl_DphyFecReadyShadow, 1) == 0 && sink.dpcd[0x120] == 0);
  // A sink that refuses: prepare changes nothing in the source; disable still clears the source and reports the failure.
  sink.fail_writes = true;
  rig.mmio.clear_log();
  CHECK(rig.link.fec_prepare(1, sink) == S::Failed && rig.mmio.writes().empty());
  rig.set(Fd::DpDphyCntl_DphyFecReadyShadow, 1, 1);
  CHECK(rig.link.fec_disable(1, &sink) == S::Failed && rig.get(Fd::DpDphyCntl_DphyFecReadyShadow, 1) == 0);
  CHECK(rig.link.fec_disable(1, nullptr) == S::Ok);
}

void test_dp_source_training() {
  Rig rig(ip(3, 0, 0));
  FakeSink sink;
  FakeTransmitter tx;
  AmdDisplayDpSource source(rig.link, tx, rig.time, 2, 4);
  Dpcd::Capabilities caps;
  caps.valid = true;
  caps.revision = 0x12;
  caps.max_link_rate_code = 0x14;
  caps.max_lanes = 4;
  caps.tps3 = true;
  caps.enhanced_framing = true;
  const DpLinkTrainer::Outcome out = DpLinkTrainer::train(sink, source, caps, 0x14, 4);
  CHECK(out.trained());
  CHECK(source.last_status() == S::Ok);
  // The source went TPS1 then TPS3 (the sink has TPS3) and completed; every drive call set four lanes.
  const auto patterns = rig.mmio.writes_to(rig.at(R::DpDphyTrainingPatternSel, 2));
  CHECK(patterns.size() >= 2 && patterns.front() == 0 && patterns.back() == 2);
  CHECK(rig.get(Fd::DpLinkCntl_DpLinkTrainingComplete, 2) == 1);
  CHECK(!tx.calls.empty() && tx.calls.back().size() == 4 && (tx.calls.back()[0] & 3) == 1);
  // Pattern numbers outside 1..4 and a refusing transmitter.
  CHECK(!source.set_pattern(5) && source.last_status() == S::BadArgument);
  CHECK(source.set_pattern(4) && rig.mmio.writes_to(rig.at(R::DpDphyTrainingPatternSel, 2)).back() == 3);
  tx.fail = true;
  CHECK(!source.set_drive(1) && source.last_status() == S::Failed);
  AmdDisplayDpSource bad_lanes(rig.link, tx, rig.time, 2, 3);
  CHECK(!bad_lanes.set_drive(0) && bad_lanes.last_status() == S::BadArgument);
  // A source whose DP block does not exist fails the training at the start.
  AmdDisplayDpSource missing(rig.link, tx, rig.time, 9, 4);
  tx.fail = false;
  const DpLinkTrainer::Outcome none = DpLinkTrainer::train(sink, missing, caps, 0x14, 4);
  CHECK(!none.trained() && missing.last_status() == S::MissingRegister);
}

// --- Stream encoder -----------------------------------------------------------------------------------------------------------------

AmdDisplayTiming timing_1080p() {
  AmdDisplayTiming t;
  t.h_total = 2200; t.h_active = 1920; t.h_front_porch = 88; t.h_sync_width = 44;
  t.v_total = 1125; t.v_active = 1080; t.v_front_porch = 4; t.v_sync_width = 5;
  return t;
}

void test_misc_and_m() {
  AmdDisplayDpStreamAttributes a;
  uint8_t m0 = 0, m1 = 0;
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::Ok && m0 == 0x20 && m1 == 0);
  a.bpc = 10;
  a.colorimetry = AmdDisplayColorimetry::RgbLimitedRange;
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::Ok && m0 == 0x48);
  a.encoding = AmdDisplayDpEncoding::YCbCr422;
  a.colorimetry = AmdDisplayColorimetry::Bt709;
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::Ok && m0 == (0x40 | 0x8 | 0x10 | 0x2));
  a.encoding = AmdDisplayDpEncoding::YCbCr444;
  a.colorimetry = AmdDisplayColorimetry::Bt601;
  a.bpc = 8;
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::Ok && m0 == (0x20 | 0x8 | 0x4));
  a.encoding = AmdDisplayDpEncoding::YCbCr420;
  a.colorimetry_in_vsc = true;
  a.bpc = 12;
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::Ok && m0 == (0x60 | 0x8) && m1 == 0x40);
  a.bpc = 16;
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::BadArgument);
  a.bpc = 8;
  a.colorimetry = AmdDisplayColorimetry::RgbFullRange;   // YCbCr with an RGB colorimetry
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::BadArgument);
  a.bpc = 6;
  a.encoding = AmdDisplayDpEncoding::Rgb;
  a.colorimetry_in_vsc = false;
  CHECK(amd_display_dp_misc(a, &m0, &m1) == S::Ok && m0 == 0);

  uint32_t m = 0;
  CHECK(amd_display_dp_video_m(148500, 10, &m) == S::Ok && m == 18022);   // 0x8000 x 148.5 / 270
  CHECK(amd_display_dp_video_m(533250, 20, &m) == S::Ok && m == uint32_t(uint64_t{0x8000} * 533250 / 540000));
  CHECK(amd_display_dp_video_m(148500, 0, &m) == S::BadArgument);
  CHECK(amd_display_dp_video_m(0, 10, &m) == S::BadArgument);
  CHECK(amd_display_dp_video_m(0xFFFFFFFF, 1, &m) == S::BadArgument);   // M beyond 24 bits
}

void test_dp_attributes() {
  Rig rig(ip(2, 0, 0));
  AmdDisplayDpStreamAttributes a;
  a.timing = timing_1080p();
  a.timing.h_sync_negative = true;
  a.bpc = 10;
  CHECK(rig.stream.set_dp_attributes(1, a, 2) == S::Ok);
  CHECK(rig.get(Fd::DpPixelFormat_DpPixelEncoding, 1) == 0 && rig.get(Fd::DpPixelFormat_DpComponentDepth, 1) == 2);
  CHECK(rig.get(Fd::DpPixelFormat_DpPixelCombine, 1) == 1);   // ODM on DCN 2.0
  CHECK(rig.get(Fd::DpMsaColorimetry_DpMsaMisc0, 1) == 0x40);
  CHECK(rig.get(Fd::DpMsaTimingParam1_DpMsaHtotal, 1) == 2200 && rig.get(Fd::DpMsaTimingParam1_DpMsaVtotal, 1) == 1125);
  CHECK(rig.get(Fd::DpMsaTimingParam2_DpMsaHstart, 1) == 192 && rig.get(Fd::DpMsaTimingParam2_DpMsaVstart, 1) == 41);
  CHECK(rig.get(Fd::DpMsaTimingParam3_DpMsaHsyncwidth, 1) == 44 && rig.get(Fd::DpMsaTimingParam3_DpMsaHsyncpolarity, 1) == 1);
  CHECK(rig.get(Fd::DpMsaTimingParam3_DpMsaVsyncwidth, 1) == 5 && rig.get(Fd::DpMsaTimingParam3_DpMsaVsyncpolarity, 1) == 0);
  CHECK(rig.get(Fd::DpMsaTimingParam4_DpMsaHwidth, 1) == 1920 && rig.get(Fd::DpMsaTimingParam4_DpMsaVheight, 1) == 1080);
  // MISC2..4 of DP_MSA_MISC are left alone.
  rig.mmio.poke(rig.at(R::DpMsaMisc, 1), 0xABCDEF00);
  a.colorimetry_in_vsc = true;
  CHECK(rig.stream.set_dp_attributes(1, a) == S::Ok && rig.mmio.peek(rig.at(R::DpMsaMisc, 1)) == 0xABCDEF40);
  // Interlace halves the vertical values.
  a.timing.interlaced = true;
  CHECK(rig.stream.set_dp_attributes(1, a) == S::Ok);
  CHECK(rig.get(Fd::DpMsaTimingParam1_DpMsaVtotal, 1) == 562 && rig.get(Fd::DpMsaTimingParam4_DpMsaVheight, 1) == 540);
  CHECK(rig.get(Fd::DpMsaTimingParam2_DpMsaVstart, 1) == 20 && rig.get(Fd::DpMsaTimingParam3_DpMsaVsyncwidth, 1) == 2);
  // Inconsistent timings and depths are refused before any write.
  rig.mmio.clear_log();
  AmdDisplayDpStreamAttributes bad = a;
  bad.timing.h_front_porch = 300;
  CHECK(rig.stream.set_dp_attributes(1, bad) == S::BadArgument);
  bad = a;
  bad.bpc = 7;
  CHECK(rig.stream.set_dp_attributes(1, bad) == S::BadArgument);
  bad = a;
  bad.timing.h_total = 0x20000;
  bad.timing.h_active = 0x1F000;
  CHECK(rig.stream.set_dp_attributes(1, bad) == S::BadArgument);
  CHECK(rig.stream.set_dp_attributes(1, a, 0) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());
}

void test_unblank_dcn10() {
  Rig rig(ip(1, 0, 0));
  AmdDisplayDpUnblank p;
  p.pixel_clock_khz = 148500;
  p.link_rate_code = 10;
  p.ycbcr420 = true;
  CHECK(rig.stream.dp_unblank(0, p) == S::Ok);
  const std::vector<uint64_t> expected = {rig.at(R::DpVidTiming), rig.at(R::DpVidN), rig.at(R::DpVidM), rig.at(R::DpVidTiming),
                                          rig.at(R::DigFeCntl), rig.at(R::DpSteerFifo), rig.at(R::DpVidStreamCntl)};
  CHECK(rig.written() == expected);
  CHECK(rig.get(Fd::DpVidN_DpVidN) == 0x8000 && rig.get(Fd::DpVidM_DpVidM) == 18022);
  CHECK(rig.get(Fd::DpVidTiming_DpVidMNGenEn) == 1 && rig.get(Fd::DpVidTiming_DpVidNMul) == 1);
  CHECK(rig.get(Fd::DigFeCntl_DigStart) == 1 && rig.get(Fd::DpVidStreamCntl_DpVidStreamEnable) == 1);
  CHECK(rig.time.total_delay_us() == 100);
  // Unknown link rate: M/N left alone.
  rig.mmio.clear_log();
  p.link_rate_code = 0;
  CHECK(rig.stream.dp_unblank(0, p) == S::Ok && rig.mmio.writes_to(rig.at(R::DpVidM)).empty());
}

void test_unblank_dcn20() {
  Rig rig(ip(2, 0, 0));
  AmdDisplayDpUnblank p;
  p.pixel_clock_khz = 594000;
  p.link_rate_code = 20;
  p.opp_count = 2;
  rig.set(Fd::DpVidStreamCntl_DpVidStreamStatus, 1, 1);
  rig.time.at(30, [&] { rig.set(Fd::DpVidStreamCntl_DpVidStreamStatus, 0, 1); });
  CHECK(rig.stream.dp_unblank(1, p) == S::Ok);
  CHECK(rig.get(Fd::DpVidTiming_DpVidNMul, 1) == 1);   // ODM
  // Stream off, status waited, DIG_START pulsed, the steer FIFO reset pulsed, then the stream on.
  const auto vid = rig.mmio.writes_to(rig.at(R::DpVidStreamCntl, 1));
  const uint32_t enable = rig.map.field(Fd::DpVidStreamCntl_DpVidStreamEnable).mask();
  CHECK(vid.size() == 2 && (vid[0] & enable) == 0 && (vid[1] & enable) != 0);
  const auto fe = rig.mmio.writes_to(rig.at(R::DigFeCntl, 1));
  const uint32_t start = rig.map.field(Fd::DigFeCntl_DigStart).mask();
  CHECK(fe.size() == 2 && (fe[0] & start) != 0 && (fe[1] & start) == 0);
  const auto steer = rig.mmio.writes_to(rig.at(R::DpSteerFifo, 1));
  CHECK(steer.size() == 2 && (steer[0] & 1) == 1 && (steer[1] & 1) == 0);
  CHECK(rig.time.total_delay_us() >= 30 + 1 + 10 + 100);
  // The status never clears: Timeout after 5000 polls; the stream stays off and nothing after the wait is written.
  Rig stuck(ip(2, 0, 0));
  stuck.set(Fd::DpVidStreamCntl_DpVidStreamStatus, 1);
  CHECK(stuck.stream.dp_unblank(0, p) == S::Timeout);
  CHECK(stuck.time.total_delay_us() >= 50000 && stuck.time.total_delay_us() <= 50010);
  CHECK(stuck.get(Fd::DpVidStreamCntl_DpVidStreamEnable) == 0 && stuck.mmio.writes_to(stuck.at(R::DpSteerFifo)).empty());
}

void test_unblank_dcn32_fifo() {
  for (const AmdDisplayIdentity id : {ip(3, 1, 4), ip(3, 2, 0)}) {
    Rig rig(id);
    CHECK(!rig.has(Fd::DigFeCntl_DigStart) && rig.has(Fd::DigFifoCtrl0_DigFifoEnable));
    rig.set(Fd::DigFeCntl_DigSymclkFeOn, 1, 2);
    // The FIFO's reset-done follows the reset bit.
    const uint64_t fifo = rig.at(R::DigFifoCtrl0, 2);
    rig.mmio.define(fifo).on_write([&rig](uint64_t v) {
      const uint32_t reset = rig.map.field(Fd::DigFifoCtrl0_DigFifoReset).take(uint32_t(v));
      rig.set(Fd::DigFifoCtrl0_DigFifoResetDone, reset, 2);
    });
    AmdDisplayDpUnblank p;
    p.pixel_clock_khz = 297000;
    p.link_rate_code = 30;
    p.two_pixels_per_container = true;
    CHECK(rig.stream.dp_unblank(2, p) == S::Ok);
    CHECK(rig.get(Fd::DpPixelFormat_DpPixelPerCycleProcessingMode, 2) == 1 && rig.get(Fd::DpVidTiming_DpVidNMul, 2) == 1);
    CHECK(rig.get(Fd::DigFifoCtrl0_DigFifoOutputPixelMode, 2) == 1);
    CHECK(rig.get(Fd::DigFifoCtrl0_DigFifoReadStartLevel, 2) == 7 && rig.get(Fd::DigFifoCtrl0_DigFifoEnable, 2) == 1);
    CHECK(rig.get(Fd::DigFifoCtrl0_DigFifoReset, 2) == 0);
    // The FIFO comes after the stream enable (its last write).
    CHECK(rig.mmio.writes().back().offset == fifo);
    bool stream_before_fifo_enable = false;
    for (const auto& w : rig.mmio.writes())
      if (w.offset == rig.at(R::DpVidStreamCntl, 2) && (w.value & 1)) stream_before_fifo_enable = true;
    CHECK(stream_before_fifo_enable);
    // A reset that never completes.
    Rig stuck(id);
    stuck.set(Fd::DigFeCntl_DigSymclkFeOn, 1);
    CHECK(stuck.stream.dp_unblank(0, p) == S::Timeout);
    CHECK(stuck.get(Fd::DigFifoCtrl0_DigFifoEnable) == 0);
    // Symbol clock off: a fixed 10 us instead of the done bit.
    Rig off(id);
    CHECK(off.stream.dp_unblank(0, p) == S::Ok && off.get(Fd::DigFifoCtrl0_DigFifoEnable) == 1);
  }
}

void test_blank() {
  Rig rig(ip(3, 0, 0));
  CHECK(rig.stream.dp_blank(0) == S::Ok && rig.mmio.writes().empty());   // already off
  rig.set(Fd::DpVidStreamCntl_DpVidStreamEnable, 1);
  rig.set(Fd::DpVidStreamCntl_DpVidStreamStatus, 1);
  rig.time.at(1000, [&] { rig.set(Fd::DpVidStreamCntl_DpVidStreamStatus, 0); });
  CHECK(rig.stream.dp_blank(0) == S::Ok);
  const auto vid = rig.mmio.writes_to(rig.at(R::DpVidStreamCntl));
  CHECK(vid.size() == 2);
  CHECK(rig.map.field(Fd::DpVidStreamCntl_DpVidStreamDisDefer).take(uint32_t(vid[0])) == 2 && (vid[0] & 1) == 1);
  CHECK((vid[1] & 1) == 0);
  CHECK(rig.mmio.writes().back().offset == rig.at(R::DpSteerFifo) && rig.get(Fd::DpSteerFifo_DpSteerFifoReset) == 1);
  // Status stuck: about 100 ms of polls, the FIFO left alone.
  Rig stuck(ip(3, 0, 0));
  stuck.set(Fd::DpVidStreamCntl_DpVidStreamEnable, 1);
  stuck.set(Fd::DpVidStreamCntl_DpVidStreamStatus, 1);
  CHECK(stuck.stream.dp_blank(0) == S::Timeout);
  CHECK(stuck.time.total_delay_us() >= 100200 && stuck.time.total_delay_us() <= 100210);
  CHECK(stuck.mmio.writes_to(stuck.at(R::DpSteerFifo)).empty());
}

void test_mst_rate() {
  Rig rig(ip(2, 0, 0));
  CHECK(rig.stream.set_mst_rate(0, 5, 2) == S::Ok);   // 2.5 slots
  CHECK(rig.get(Fd::DpMseRateCntl_DpMseRateX) == 2 && rig.get(Fd::DpMseRateCntl_DpMseRateY) == (1u << 25));
  CHECK(rig.stream.set_mst_rate(0, 10, 3) == S::Ok);   // 3.333..: Y rounded up
  CHECK(rig.get(Fd::DpMseRateCntl_DpMseRateX) == 3 && rig.get(Fd::DpMseRateCntl_DpMseRateY) == 22369622);
  CHECK(rig.stream.set_mst_rate(0, 0, 0) == S::BadArgument);
  CHECK(rig.stream.set_mst_rate(0, 64, 1) == S::BadArgument);   // X is 6 bits
  rig.set(Fd::DpMseRateUpdate_DpMseRateUpdatePending, 1);
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.stream.set_mst_rate(0, 5, 2) == S::Timeout && rig.time.total_delay_us() - before >= 500);
}

void test_hdmi_setup() {
  Rig rig(ip(3, 0, 0));
  AmdDisplayHdmiAttributes a;
  a.bpc = 10;
  a.tmds_character_khz = 742500;
  CHECK(rig.stream.hdmi_setup(1, a) == S::Ok);
  CHECK(rig.get(Fd::DigClockPattern_DigClockPattern, 1) == 0x1F);
  const auto fe = rig.mmio.writes_to(rig.at(R::DigFeCntl, 1));
  const uint32_t start = rig.map.field(Fd::DigFeCntl_DigStart).mask();
  CHECK(fe.size() >= 3 && (fe[0] & start) != 0 && (fe[1] & start) == 0);   // the DCN 3.0 pulse
  CHECK(rig.mmio.writes().front().offset == rig.at(R::DigClockPattern, 1));
  CHECK(rig.get(Fd::HdmiControl_HdmiPacketGenVersion, 1) == 1 && rig.get(Fd::HdmiControl_HdmiKeepoutMode, 1) == 1);
  CHECK(rig.get(Fd::HdmiControl_HdmiNoExtraNullPacketFilled, 1) == 1);
  CHECK(rig.get(Fd::HdmiControl_HdmiDeepColorEnable, 1) == 1 && rig.get(Fd::HdmiControl_HdmiDeepColorDepth, 1) == 1);
  CHECK(rig.get(Fd::HdmiControl_HdmiDataScrambleEn, 1) == 1 && rig.get(Fd::HdmiControl_HdmiClockChannelRate, 1) == 1);
  CHECK(rig.get(Fd::HdmiVbiPacketControl_HdmiGcCont, 1) == 1 && rig.get(Fd::HdmiVbiPacketControl_HdmiGcSend, 1) == 1);
  CHECK(rig.get(Fd::HdmiVbiPacketControl_HdmiNullSend, 1) == 1);
  CHECK(rig.get(Fd::HdmiInfoframeControl0_HdmiAudioInfoSend, 1) == 1 && rig.get(Fd::HdmiInfoframeControl1_HdmiAudioInfoLine, 1) == 2);
  CHECK(rig.get(Fd::HdmiGc_HdmiGcAvmute, 1) == 0);
  CHECK(rig.get(Fd::DigFeCntl_TmdsPixelEncoding, 1) == 0);
  // 4:2:2 at 12 bpc below 340 MHz with the sink asking for scrambling: no deep colour, the 4:2:2 encoding, scrambling at rate 0.
  a.bpc = 12;
  a.encoding = AmdDisplayPixelEncoding::YCbCr422;
  a.tmds_character_khz = 297000;
  a.scramble_below_340 = true;
  CHECK(rig.stream.hdmi_setup(1, a) == S::Ok);
  CHECK(rig.get(Fd::HdmiControl_HdmiDeepColorEnable, 1) == 0 && rig.get(Fd::HdmiControl_HdmiDeepColorDepth, 1) == 2);
  CHECK(rig.get(Fd::DigFeCntl_TmdsPixelEncoding, 1) == 1);
  CHECK(rig.get(Fd::HdmiControl_HdmiDataScrambleEn, 1) == 1 && rig.get(Fd::HdmiControl_HdmiClockChannelRate, 1) == 0);
  a.scramble_below_340 = false;
  a.bpc = 8;
  CHECK(rig.stream.hdmi_setup(1, a) == S::Ok && rig.get(Fd::HdmiControl_HdmiDataScrambleEn, 1) == 0 && rig.get(Fd::HdmiControl_HdmiDeepColorEnable, 1) == 0);
  rig.mmio.clear_log();
  a.bpc = 9;
  CHECK(rig.stream.hdmi_setup(1, a) == S::BadArgument && rig.mmio.writes().empty());
  CHECK(rig.stream.set_av_mute(1, true) == S::Ok && rig.get(Fd::HdmiGc_HdmiGcAvmute, 1) == 1);

  // DCN 2.0 has no DIG_START pulse in the TMDS setup; DCN 3.2 has no DIG_START at all.
  for (const AmdDisplayIdentity id : {ip(2, 0, 0), ip(3, 2, 0)}) {
    Rig other(id);
    AmdDisplayHdmiAttributes b;
    CHECK(other.stream.hdmi_setup(0, b) == S::Ok);
    if (other.has(Fd::DigFeCntl_DigStart)) CHECK(other.get(Fd::DigFeCntl_DigStart) == 0 && other.mmio.writes_to(other.at(R::DigFeCntl)).size() == 1);
    CHECK(other.time.total_delay_us() == 0);
  }
  Rig dvi(ip(3, 0, 0));
  dvi.set(Fd::DigFeCntl_TmdsPixelEncoding, 1);
  CHECK(dvi.stream.dvi_setup(0) == S::Ok && dvi.get(Fd::DigFeCntl_TmdsPixelEncoding) == 0 && dvi.get(Fd::DigClockPattern_DigClockPattern) == 0x1F);
  CHECK(dvi.mmio.writes_to(dvi.at(R::HdmiControl)).empty());
}

// An I2C bus with an SCDC sink at 0x54.
class FakeScdc final : public II2cBus {
 public:
  uint8_t regs[256] = {};
  uint8_t pointer = 0;
  int fail_at = -1;   // the transfer number that fails
  int transfers = 0;
  std::vector<std::pair<uint8_t, uint8_t>> written;   // offset, value
  bool transfer(ArrayView<Message> messages) override {
    if (transfers++ == fail_at) return false;
    for (const Message& m : messages) {
      if (m.address != 0x54) return false;
      if (m.read) {
        for (uint64_t i = 0; i < m.data.size(); ++i) m.data[i] = regs[uint8_t(pointer + i)];
      } else {
        if (m.data.size() == 0) return false;
        pointer = m.data[0];
        for (uint64_t i = 1; i < m.data.size(); ++i) {
          regs[uint8_t(pointer + i - 1)] = m.data[i];
          written.push_back({uint8_t(pointer + i - 1), m.data[i]});
        }
      }
    }
    return true;
  }
};

void test_scdc() {
  FakeScdc sink;
  sink.regs[1] = 1;
  CHECK(amd_display_scdc_configure(sink, 594000, false) == S::Ok);
  CHECK(sink.written.size() == 2 && sink.written[0] == std::make_pair(uint8_t(2), uint8_t(1)) && sink.written[1] == std::make_pair(uint8_t(0x20), uint8_t(3)));
  FakeScdc old;
  CHECK(amd_display_scdc_configure(old, 297000, true) == S::Ok);
  CHECK(old.written.size() == 1 && old.regs[0x20] == 1);
  FakeScdc plain;
  CHECK(amd_display_scdc_configure(plain, 148500, false) == S::Ok && plain.regs[0x20] == 0);
  for (int at = 0; at < 3; ++at) {
    FakeScdc failing;
    failing.regs[1] = 1;
    failing.fail_at = at;
    CHECK(amd_display_scdc_configure(failing, 594000, false) == S::Failed);
  }
}

AmdDisplayInfoPacket packet(uint8_t seed) {
  AmdDisplayInfoPacket p;
  p.valid = true;
  for (uint32_t i = 0; i < 4; ++i) p.header[i] = uint8_t(seed + i);
  for (uint32_t i = 0; i < 32; ++i) p.payload[i] = uint8_t(seed * 3 + i);
  return p;
}
uint32_t le(const uint8_t* b) { return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24; }

void test_afmt_packet() {
  Rig rig(ip(1, 0, 0));
  const AmdDisplayInfoPacket p = packet(0x80);
  CHECK(rig.stream.write_generic_packet(1, 5, p, true) == S::Ok);
  std::vector<uint64_t> expected = {rig.at(R::AfmtCntl, 1), rig.at(R::AfmtVbiPacketControl, 1), rig.at(R::AfmtVbiPacketControl, 1), rig.at(R::AfmtGenericHdr, 1)};
  const R generic[8] = {R::AfmtGeneric0, R::AfmtGeneric1, R::AfmtGeneric2, R::AfmtGeneric3, R::AfmtGeneric4, R::AfmtGeneric5, R::AfmtGeneric6, R::AfmtGeneric7};
  for (R g : generic) expected.push_back(rig.at(g, 1));
  expected.push_back(rig.at(R::AfmtVbiPacketControl1, 1));
  CHECK(rig.written() == expected);
  CHECK(rig.get(Fd::AfmtCntl_AfmtAudioClockEn, 1) == 1 && rig.get(Fd::AfmtVbiPacketControl_AfmtGenericIndex, 1) == 5);
  CHECK(rig.mmio.peek(rig.at(R::AfmtGenericHdr, 1)) == le(p.header));
  for (uint32_t k = 0; k < 8; ++k) CHECK(rig.mmio.peek(rig.at(generic[k], 1)) == le(p.payload + 4 * k));
  CHECK(rig.get(Fd::AfmtVbiPacketControl1_AfmtGeneric5ImmediateUpdate, 1) == 1);
  CHECK(rig.stream.write_generic_packet(1, 2, p, false) == S::Ok && rig.get(Fd::AfmtVbiPacketControl1_AfmtGeneric2FrameUpdate, 1) == 1);
  CHECK(rig.stream.write_generic_packet(1, 8, p, true) == S::BadArgument);
  // The hardware keeps reading the packet memory: Timeout after 50 polls, nothing loaded.
  rig.set(Fd::AfmtVbiPacketControl_AfmtGenericConflict, 1, 1);
  rig.mmio.clear_log();
  const uint64_t before = rig.time.total_delay_us();
  CHECK(rig.stream.write_generic_packet(1, 0, p, true) == S::Timeout);
  CHECK(rig.time.total_delay_us() - before == 500 && rig.mmio.writes_to(rig.at(R::AfmtGenericHdr, 1)).empty());
}

void test_vpg_packet() {
  Rig rig(ip(3, 0, 0));
  const AmdDisplayInfoPacket p = packet(0x10);
  CHECK(rig.stream.write_generic_packet(2, 6, p, false) == S::Ok);
  CHECK(rig.get(Fd::VpgGenericPacketAccessCtrl_VpgGenericDataIndex, 2) == 54);
  const auto data = rig.mmio.writes_to(rig.at(R::VpgGenericPacketData, 2));
  CHECK(data.size() == 9 && data[0] == le(p.header));
  for (uint32_t k = 0; k < 8; ++k) CHECK(data[1 + k] == le(p.payload + 4 * k));
  CHECK(rig.get(Fd::VpgGspFrameUpdateCtrl_VpgGeneric6FrameUpdate, 2) == 1 && rig.get(Fd::VpgGenericStatus_VpgGenericConflictClr, 2) == 1);
  CHECK(rig.stream.write_generic_packet(2, 14, p, true) == S::Ok && rig.get(Fd::VpgGspImmediateUpdateCtrl_VpgGeneric14ImmediateUpdate, 2) == 1);
  CHECK(rig.get(Fd::VpgGenericPacketAccessCtrl_VpgGenericDataIndex, 2) == 126);
  CHECK(rig.stream.write_generic_packet(2, 15, p, true) == S::BadArgument);
  rig.set(Fd::VpgGenericStatus_VpgGenericConflictOccured, 1, 2);
  CHECK(rig.stream.write_generic_packet(2, 0, p, true) == S::Timeout);
}

void test_hdmi_packets() {
  {
    Rig rig(ip(1, 0, 0));
    AmdDisplayHdmiPackets packets;
    packets.avi = packet(1);
    packets.hdr_static = packet(2);
    CHECK(rig.stream.set_hdmi_packets(0, packets) == S::Ok);
    // DCN 1.x slots: AVI 0, HDR 5; both continuous, sent, on line 2; the vendor slot 3 stopped.
    CHECK(rig.get(Fd::HdmiGenericPacketControl0_HdmiGeneric0Send) == 1 && rig.get(Fd::HdmiGenericPacketControl0_HdmiGeneric0Cont) == 1);
    CHECK(rig.get(Fd::HdmiGenericPacketControl0_HdmiGeneric0Line) == 2);
    CHECK(rig.get(Fd::HdmiGenericPacketControl2_HdmiGeneric5Send) == 1 && rig.get(Fd::HdmiGenericPacketControl2_HdmiGeneric5Line) == 2);
    CHECK(rig.get(Fd::HdmiGenericPacketControl1_HdmiGeneric3Send) == 0 && rig.get(Fd::HdmiGenericPacketControl1_HdmiGeneric3Line) == 0);
    CHECK(rig.get(Fd::HdmiDbControl_HdmiDbDisable) == 1);
    CHECK(rig.mmio.writes().back().offset == rig.at(R::HdmiDbControl));
    // VTEM has no slot before DCN 3.0: refused with nothing written.
    rig.mmio.clear_log();
    packets.vtem = packet(3);
    CHECK(rig.stream.set_hdmi_packets(0, packets) == S::BadArgument && rig.mmio.writes().empty());
  }
  {
    Rig rig(ip(3, 0, 0));
    AmdDisplayHdmiPackets packets;
    packets.vendor = packet(4);
    packets.vtem = packet(5);
    CHECK(rig.stream.set_hdmi_packets(1, packets) == S::Ok);
    CHECK(rig.get(Fd::HdmiGenericPacketControl0_HdmiGeneric1Send, 1) == 1 && rig.get(Fd::HdmiGenericPacketControl1_HdmiGeneric1Line, 1) == 2);
    CHECK(rig.get(Fd::HdmiGenericPacketControl0_HdmiGeneric6Send, 1) == 1 && rig.get(Fd::HdmiGenericPacketControl4_HdmiGeneric6Line, 1) == 2);
    CHECK(rig.get(Fd::HdmiGenericPacketControl0_HdmiGeneric0Send, 1) == 0);
    // The vendor packet went into VPG slot 1 (index 9), VTEM into slot 6 (index 54).
    CHECK(rig.mmio.writes_to(rig.at(R::VpgGenericPacketData, 1)).size() == 18);
    CHECK(rig.get(Fd::VpgGspImmediateUpdateCtrl_VpgGeneric1ImmediateUpdate, 1) == 1 && rig.get(Fd::VpgGspImmediateUpdateCtrl_VpgGeneric6ImmediateUpdate, 1) == 1);
  }
  uint32_t slot = 0;
  CHECK(amd_display_hdmi_slot(AmdDcnGroup::Dcn2, AmdDisplayHdmiPacketRole::HfVsif, &slot) && slot == 1);
  CHECK(amd_display_hdmi_slot(AmdDcnGroup::Dcn32, AmdDisplayHdmiPacketRole::HfVsif, &slot) && slot == 5);
  CHECK(amd_display_hdmi_slot(AmdDcnGroup::Dcn31, AmdDisplayHdmiPacketRole::Spd, &slot) && slot == 3);
  CHECK(!amd_display_hdmi_slot(AmdDcnGroup::Dcn1, AmdDisplayHdmiPacketRole::Vtem, &slot));
  CHECK(!amd_display_hdmi_slot(AmdDcnGroup::None, AmdDisplayHdmiPacketRole::Avi, &slot));
}

void test_dp_packets() {
  Rig rig(ip(2, 0, 0));
  AmdDisplayDpPackets packets;
  packets.vsc = packet(7);
  packets.hdr_static = packet(8);
  packets.firmware_owns_hdr = true;
  rig.set(Fd::DpSecCntl_DpSecGsp3Enable, 1);   // the firmware's: left as it is
  CHECK(rig.stream.set_dp_packets(0, packets) == S::Ok);
  CHECK(rig.get(Fd::DpSecCntl_DpSecGsp0Enable) == 1 && rig.get(Fd::DpSecCntl_DpSecGsp2Enable) == 0 && rig.get(Fd::DpSecCntl_DpSecGsp3Enable) == 1);
  CHECK(rig.get(Fd::DpSecCntl_DpSecStreamEnable) == 1);
  // Slot 0 loaded, slot 3 not (only one AFMT index write sequence).
  CHECK(rig.mmio.writes_to(rig.at(R::AfmtGenericHdr)).size() == 1 && rig.get(Fd::AfmtVbiPacketControl_AfmtGenericIndex) == 0);
  // Nothing valid and nothing else on: no master enable.
  Rig empty(ip(3, 2, 0));
  CHECK(empty.stream.set_dp_packets(0, AmdDisplayDpPackets()) == S::Ok && empty.get(Fd::DpSecCntl_DpSecStreamEnable) == 0);
  // Adaptive sync in slot 5.
  AmdDisplayDpPackets as;
  as.adaptive_sync = packet(9);
  CHECK(empty.stream.set_dp_packets(0, as) == S::Ok && empty.get(Fd::DpSecCntl_DpSecGsp5Enable) == 1 && empty.get(Fd::DpSecCntl_DpSecStreamEnable) == 1);
  CHECK(empty.get(Fd::VpgGenericPacketAccessCtrl_VpgGenericDataIndex) == 45);
}

void test_pps() {
  uint8_t pps[128];
  for (uint32_t i = 0; i < 128; ++i) pps[i] = uint8_t(i * 7);
  Rig rig(ip(3, 0, 0));
  CHECK(rig.stream.set_dp_pps(0, ConstByteView(pps, 128)) == S::Ok);
  const auto data = rig.mmio.writes_to(rig.at(R::VpgGenericPacketData));
  CHECK(data.size() == 36);
  CHECK(data[0] == (0x10u << 8 | 127u << 16) && data[9] == data[0]);
  CHECK(data[1] == le(pps) && data[10] == le(pps + 32) && data[35] == le(pps + 124));
  CHECK(rig.get(Fd::VpgGspImmediateUpdateCtrl_VpgGeneric11ImmediateUpdate) == 1 && rig.get(Fd::VpgGspImmediateUpdateCtrl_VpgGeneric14ImmediateUpdate) == 1);
  CHECK(rig.get(Fd::DpSecCntl2_DpSecGsp11Pps) == 1 && rig.get(Fd::AfmtCntl_AfmtAudioClockEn) == 1);
  CHECK(rig.get(Fd::DpGsp11Cntl_DpSecGsp11LineNum) == 2 && rig.get(Fd::DpGsp11Cntl_DpSecGsp11Enable) == 1);
  CHECK(rig.get(Fd::DpMsaVbidMisc_DpVbid6LineReference) == 0 && rig.get(Fd::DpMsaVbidMisc_DpVbid6LineNum) == 3);
  CHECK(rig.get(Fd::DpSecCntl_DpSecStreamEnable) == 1);
  CHECK(rig.stream.set_dp_pps(0, ConstByteView()) == S::Ok);
  CHECK(rig.get(Fd::DpGsp11Cntl_DpSecGsp11Enable) == 0 && rig.get(Fd::DpSecCntl2_DpSecGsp11Pps) == 0);
  rig.mmio.clear_log();
  CHECK(rig.stream.set_dp_pps(0, ConstByteView(pps, 100)) == S::BadArgument && rig.mmio.writes().empty());
  Rig r20(ip(2, 0, 0));
  CHECK(r20.stream.set_dp_pps(0, ConstByteView(pps, 128)) == S::NotSupported && r20.mmio.writes().empty());
}

void test_unsupported() {
  for (const AmdDisplayIdentity id : {ip(3, 5, 0), ip(4, 0, 1), amd_display_identify_by_family(uint16_t(AmdGpuFamily::Vi), 0x50, 0x67DF)}) {
    Rig rig(id);
    CHECK(!rig.stream.supported());
    AmdDisplayDpUnblank p;
    CHECK(rig.stream.dp_unblank(0, p) == S::NotSupported);
    CHECK(rig.stream.dp_blank(0) == S::NotSupported);
    CHECK(rig.stream.hdmi_setup(0, AmdDisplayHdmiAttributes()) == S::NotSupported);
    CHECK(rig.stream.write_generic_packet(0, 0, packet(1), true) == S::NotSupported);
    CHECK(rig.mmio.writes().empty());
  }
  // A dead device: the stream reads as enabled with the status stuck at 1, so blank times out without touching the FIFO.
  Rig dead(ip(3, 0, 0));
  dead.mmio.set_dead(true);
  CHECK(dead.stream.dp_blank(0) == S::Timeout);
}

}  // namespace

int main() {
  test_back_end();
  test_training_pattern();
  test_compliance();
  test_configure_and_psr();
  test_mst_slots();
  test_fec();
  test_dp_source_training();
  test_misc_and_m();
  test_dp_attributes();
  test_unblank_dcn10();
  test_unblank_dcn20();
  test_unblank_dcn32_fifo();
  test_blank();
  test_mst_rate();
  test_hdmi_setup();
  test_scdc();
  test_afmt_packet();
  test_vpg_packet();
  test_hdmi_packets();
  test_dp_packets();
  test_pps();
  test_unsupported();
  if (g_failed) {
    printf("AmdDisplayEncoderTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayEncoderTest: all passed\n");
  return 0;
}
