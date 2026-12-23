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

// The HPO DP engines (DisplayCore.md 12.13, Sequences.md section 1) against register models of DCN 3.1.2, 3.1.4, 3.2, 4.0.1 and 6.0:
// the generated register placement (synthesised stream encoders, the laid-out MSA, GSP, VC and custom-pattern groups), the bandwidth
// arithmetic of 1.6, the link encoder (enable with and without the DPHY reset, modes, test patterns, the time-slot table and VC rate
// with their pending waits), the stream encoder (enable with the reset handshake, the stream mapper, unblank and blank order, pixel
// format, MSA words, hblank, SDPs through the encoder's own VPG, PPS, audio), the DCCG stream clocks, the OTG output mux, and the SST
// payload allocation with ACT against a fake sink, with the failure paths of each.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdDisplayDpSink.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHpoDp.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_display;
using namespace drivertest;
using amd_display_test::FakeDpSink;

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
  AmdDisplayIdentity id;
  AmdDisplayRegisterMap map;
  AmdDisplayHpoDpLinkEncoder link;
  AmdDisplayHpoDpStreamEncoder stream;
  explicit Rig(AmdDisplayIdentity identity)
      : id(identity), map(mmio, amd_display_register_table(identity.version), amd_display_default_segments(identity)), link(map, time, identity), stream(map, time, identity) {}
  uint64_t at(R reg, uint32_t instance = 0) const {
    uint64_t offset = 0;
    return map.offset(reg, instance, &offset) ? offset : ~uint64_t{0};
  }
  uint64_t at(Fd f, uint32_t instance = 0) const { return at(kAmdDisplayFieldRegister[uint32_t(f)], instance); }
  uint32_t get(Fd f, uint32_t instance = 0) const { return map.field(f).take(uint32_t(mmio.peek(at(f, instance)))); }
  uint32_t get_at(uint64_t offset, Fd f) const { return map.field(f).take(uint32_t(mmio.peek(offset))); }
  void set(Fd f, uint32_t v, uint32_t instance = 0) { mmio.poke_bits(at(f, instance), map.field(f).place(v), map.field(f).mask()); }
  // Model a RESET / RESET_DONE pair: RESET_DONE follows RESET.
  void follow(Fd reset, Fd done, uint32_t instance) {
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
};

// --- Generated placement ------------------------------------------------------------------------------------------------------------

void test_register_placement() {
  // DCN 3.1.2 lists DP_SYM32_ENC0 only: encoder k sits at encoder 0 + k x the DP_STREAM_ENC stride (0xD4 dwords).
  Rig r31(ip(3, 1, 2));
  CHECK(r31.at(R::DpSym32EncControl, 1) - r31.at(R::DpSym32EncControl, 0) == 0xD4 * 4);
  CHECK(r31.at(R::DpSym32EncControl, 3) - r31.at(R::DpSym32EncControl, 0) == 3 * 0xD4 * 4);
  CHECK(r31.at(R::DpSym32EncControl, 0) - r31.at(R::DpStreamEncClockControl, 0) == 0x3A * 4);
  // DCN 6.0 lists all four: the same rule gives the listed offsets (0x3663, 0x373D).
  Rig r60(ip(6, 0, 0));
  CHECK(r60.at(R::DpSym32EncControl, 1) - r60.at(R::DpSym32EncControl, 0) == 0xDA * 4);
  // HPO on DCN 3.1+, not before.
  Rig r30(ip(3, 0, 0));
  CHECK(!r30.map.has(R::DpSym32EncControl) && !r30.link.supported() && !r30.stream.supported());
  CHECK(r30.link.enable(0, 4) == S::NotSupported && r30.stream.enable(0, 0) == S::NotSupported);
  CHECK(r31.link.link_encoders() == 2 && r31.stream.stream_encoders() == 4);
  Rig r401(ip(4, 1, 0));
  CHECK(r401.link.link_encoders() == 4 && r401.stream.stream_encoders() == 4);
}

// --- Bandwidth ----------------------------------------------------------------------------------------------------------------------

void test_bandwidth() {
  CHECK(amd_display_uhbr_bandwidth_kbps(kAmdDisplayUhbr10, 4) == 38684000);   // 1000 x 10000 x 4 x 0.9671
  CHECK(amd_display_uhbr_bandwidth_kbps(kAmdDisplayUhbr20, 4) == 77368000);
  CHECK(amd_display_uhbr_bandwidth_kbps(kAmdDisplayUhbr13_5, 1) == 13055850);
  CHECK(amd_display_uhbr_bandwidth_kbps(kAmdDisplayUhbr10, 3) == 0 && amd_display_uhbr_bandwidth_kbps(810, 4) == 0);

  // 3840x2160 at 60 Hz, 10 bpc RGB: 594000 kHz x 30 bit = 17 820 000 kb/s on UHBR10 x 4: 29.48 slots, 30 given.
  const uint64_t link = amd_display_uhbr_bandwidth_kbps(kAmdDisplayUhbr10, 4);
  AmdDisplayHpoSlots slots;
  CHECK(amd_display_hpo_slots(17820000, link, &slots) == S::Ok && slots.count == 30);
  CHECK(slots.numerator == 17820000ull * 64 && slots.denominator == link);
  const AmdDisplayHpoVcRate rate = amd_display_hpo_vc_rate(slots);
  CHECK(rate.x == 29);
  const uint64_t remainder = slots.numerator % slots.denominator;
  CHECK(rate.y == uint32_t(((remainder << 25) + link - 1) / link));
  CHECK(rate.y > 0 && rate.y < (1u << 25));
  // An exact number of slots: Y = 0.
  AmdDisplayHpoSlots exact;
  CHECK(amd_display_hpo_slots(link / 2, link, &exact) == S::Ok && exact.count == 32);
  const AmdDisplayHpoVcRate whole = amd_display_hpo_vc_rate(exact);
  CHECK(whole.x == 32 && whole.y == 0);
  // A fraction so close to the next slot that ceil(fraction x 2^25) reaches 2^25: carried into X.
  AmdDisplayHpoSlots nearly{(uint64_t(1) << 31) * 3 - 1, uint64_t(1) << 31, 3};
  const AmdDisplayHpoVcRate carried = amd_display_hpo_vc_rate(nearly);
  CHECK(carried.x == 3 && carried.y == 0);
  // Refusals.
  CHECK(amd_display_hpo_slots(0, link, &slots) == S::BadArgument);
  CHECK(amd_display_hpo_slots(1000, 0, &slots) == S::BadArgument);
  CHECK(amd_display_hpo_slots(link + 1, link, &slots) == S::BadArgument);   // more than 64 slots
  CHECK(amd_display_hpo_slots(uint64_t(1) << 33, uint64_t(1) << 33, &slots) == S::BadArgument);

  // Hblank: 280 pixels of blank at 594 MHz with 17.82 Gb/s: floor(280 x 17820000 / (594000 x 128)) = 65.
  uint32_t width = 0;
  CHECK(amd_display_hpo_hblank_width(280, 594000, 17820000, &width) == S::Ok && width == 65);
  CHECK(amd_display_hpo_hblank_width(280, 0, 17820000, &width) == S::BadArgument);
  CHECK(amd_display_hpo_hblank_width(0xFFFFFFFF, 1, 0xFFFFFFFF, &width) == S::BadArgument);   // beyond the 16-bit field
  // MST PBN.
  const AmdDisplayRatio per_slot = amd_display_pbn_per_slot(link);
  CHECK(per_slot.numerator == link && per_slot.denominator == 432000);
  const AmdDisplayRatio pbn = amd_display_stream_pbn(17820000);
  CHECK(pbn.numerator == 17820000ull * 64 && pbn.denominator == 432000);
}

// --- Link encoder -------------------------------------------------------------------------------------------------------------------

void test_link_enable() {
  Rig rig(ip(3, 1, 2));
  // Not running: the clock, a reset pulse, then enable with precoder and the lane code.
  CHECK(rig.link.enable(1, 4) == S::Ok);
  CHECK(rig.get(Fd::DpLinkEncClockControl_DpLinkEncClockEn, 1) == 1);
  CHECK(rig.get(Fd::DpDphySym32Control_DphyEnable, 1) == 1 && rig.get(Fd::DpDphySym32Control_PrecoderEnable, 1) == 1);
  CHECK(rig.get(Fd::DpDphySym32Control_NumLanes, 1) == 3 && rig.get(Fd::DpDphySym32Control_DphyReset, 1) == 0);
  const auto control = rig.mmio.writes_to(rig.at(R::DpDphySym32Control, 1));
  const uint32_t reset = rig.map.field(Fd::DpDphySym32Control_DphyReset).mask();
  CHECK(control.size() == 3 && (control[0] & reset) && !(control[1] & reset));
  CHECK(rig.mmio.writes().front().offset == rig.at(R::DpLinkEncClockControl, 1));   // the clock first
  // Already running: no reset.
  rig.mmio.clear_log();
  rig.set(Fd::DpDphySym32Status_Status, 1, 1);
  CHECK(rig.link.enable(1, 2) == S::Ok && rig.get(Fd::DpDphySym32Control_NumLanes, 1) == 1);
  CHECK(rig.mmio.writes_to(rig.at(R::DpDphySym32Control, 1)).size() == 1);
  CHECK(rig.link.enable(1, 1) == S::Ok && rig.get(Fd::DpDphySym32Control_NumLanes, 1) == 0);
  // Disable: DPHY off, then the clock.
  rig.mmio.clear_log();
  CHECK(rig.link.disable(1) == S::Ok);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::DpDphySym32Control, 1), rig.at(R::DpLinkEncClockControl, 1)}));
  CHECK(rig.get(Fd::DpDphySym32Control_DphyEnable, 1) == 0 && rig.get(Fd::DpLinkEncClockControl_DpLinkEncClockEn, 1) == 0);
  // Refusals before any write.
  rig.mmio.clear_log();
  CHECK(rig.link.enable(0, 3) == S::BadArgument);
  CHECK(rig.link.enable(2, 4) == S::BadArgument);   // DCN 3.1.2 has two HPO link encoders
  CHECK(rig.mmio.writes().empty());
}

void test_link_patterns() {
  Rig rig(ip(3, 1, 4));
  CHECK(rig.link.set_mode(0, AmdDisplayHpoMode::Tps1) == S::Ok && rig.get(Fd::DpDphySym32Control_Mode) == 0);
  CHECK(rig.link.set_mode(0, AmdDisplayHpoMode::Tps2) == S::Ok && rig.get(Fd::DpDphySym32Control_Mode) == 1);
  CHECK(rig.link.set_mode(0, AmdDisplayHpoMode::Active) == S::Ok && rig.get(Fd::DpDphySym32Control_Mode) == 2);
  CHECK(rig.link.set_mode(0, AmdDisplayHpoMode::TestPattern) == S::BadArgument);
  // Per-lane patterns: lane 0 PRBS31, lane 1 square wave, lane 2 custom, lane 3 TPS2; MODE 3 after the configuration.
  const AmdDisplayHpoLaneTest lanes[4] = {{AmdDisplayHpoLanePattern::Prbs, AmdDisplayHpoPrbs::Prbs31},
                                          {AmdDisplayHpoLanePattern::SquareWave, AmdDisplayHpoPrbs::Prbs23},
                                          {AmdDisplayHpoLanePattern::Custom, AmdDisplayHpoPrbs::Prbs7},
                                          {AmdDisplayHpoLanePattern::Tps2, AmdDisplayHpoPrbs::Prbs7}};
  rig.mmio.clear_log();
  CHECK(rig.link.set_test_pattern(0, ArrayView<const AmdDisplayHpoLaneTest>(lanes, 4)) == S::Ok);
  CHECK(rig.get(Fd::DpDphySym32TpConfig_TpSelect0) == 2 && rig.get(Fd::DpDphySym32TpConfig_TpPrbsSel0) == 5);
  CHECK(rig.get(Fd::DpDphySym32TpConfig_TpSelect1) == 4 && rig.get(Fd::DpDphySym32TpConfig_TpPrbsSel1) == 0);   // PRBS select only for PRBS
  CHECK(rig.get(Fd::DpDphySym32TpConfig_TpSelect2) == 3 && rig.get(Fd::DpDphySym32TpConfig_TpSelect3) == 1);
  CHECK(rig.get(Fd::DpDphySym32Control_Mode) == 3);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::DpDphySym32TpConfig), rig.at(R::DpDphySym32Control)}));
  // Two lanes: lanes 2 and 3 back to TPS1.
  CHECK(rig.link.set_test_pattern(0, ArrayView<const AmdDisplayHpoLaneTest>(lanes, 2)) == S::Ok);
  CHECK(rig.get(Fd::DpDphySym32TpConfig_TpSelect2) == 0 && rig.get(Fd::DpDphySym32TpConfig_TpSelect3) == 0);
  CHECK(rig.link.set_test_pattern(0, ArrayView<const AmdDisplayHpoLaneTest>(lanes, 0)) == S::BadArgument);
  const AmdDisplayHpoLaneTest bad[1] = {{AmdDisplayHpoLanePattern(7), AmdDisplayHpoPrbs::Prbs7}};
  CHECK(rig.link.set_test_pattern(0, ArrayView<const AmdDisplayHpoLaneTest>(bad, 1)) == S::BadArgument);
  // The 264-bit custom pattern: three bytes per register, least significant first, in TP_CUSTOM0..10.
  uint8_t pattern[kAmdDisplayHpoCustomPatternBytes];
  for (uint32_t i = 0; i < kAmdDisplayHpoCustomPatternBytes; ++i) pattern[i] = uint8_t(0x10 + i);
  CHECK(rig.link.set_custom_pattern(0, ConstByteView(pattern, sizeof(pattern))) == S::Ok);
  const uint64_t custom0 = rig.at(R::DpDphySym32TpCustom0);
  CHECK(rig.mmio.peek(custom0) == 0x121110 && rig.mmio.peek(custom0 + 4) == 0x151413 && rig.mmio.peek(custom0 + 40) == 0x302F2E);
  CHECK(rig.link.set_custom_pattern(0, ConstByteView(pattern, 32)) == S::BadArgument);
  CHECK(rig.link.set_square_wave(0, 0x40) == S::Ok && rig.get(Fd::DpDphySym32TpSqPulse_TpSqPulseWidth) == 0x40);
  CHECK(rig.link.set_square_wave(0, 0x100) == S::BadArgument);
}

void test_link_slots() {
  Rig rig(ip(3, 1, 2));
  // Two MST channels: stream encoders 2 (20 slots) and 0 (10 slots); the other two channels cleared; apply at the next ACT.
  const uint64_t vc0 = rig.at(R::DpDphySym32SatVc0, 1);
  rig.mmio.poke(vc0 + 12, 0xFFFF);   // stale VC 3
  const AmdDisplayHpoVcSlots channels[2] = {{2, 20}, {0, 10}};
  CHECK(rig.link.set_slots(1, ArrayView<const AmdDisplayHpoVcSlots>(channels, 2), true) == S::Ok);
  CHECK(rig.get_at(vc0, Fd::DpDphySym32SatVc0_SatStreamSource) == 2 && rig.get_at(vc0, Fd::DpDphySym32SatVc0_SatSlotCount) == 20);
  CHECK(rig.get_at(vc0 + 4, Fd::DpDphySym32SatVc0_SatStreamSource) == 0 && rig.get_at(vc0 + 4, Fd::DpDphySym32SatVc0_SatSlotCount) == 10);
  CHECK(rig.mmio.peek(vc0 + 8) == 0 && rig.mmio.peek(vc0 + 12) == 0);
  CHECK(rig.get(Fd::DpDphySym32SatUpdate_SatUpdate, 1) == 1);
  CHECK(rig.mmio.writes().back().offset == rig.at(R::DpDphySym32SatUpdate, 1));
  // At once: SAT_UPDATE = 2.
  CHECK(rig.link.set_slots(1, ArrayView<const AmdDisplayHpoVcSlots>(channels, 1), false) == S::Ok && rig.get(Fd::DpDphySym32SatUpdate_SatUpdate, 1) == 2);
  // The update never applied: Timeout after 100 us x 200.
  rig.set(Fd::DpDphySym32Status_SatUpdatePending, 1, 1);
  const uint64_t before = rig.time.now_us();
  CHECK(rig.link.set_slots(1, ArrayView<const AmdDisplayHpoVcSlots>(channels, 1), true) == S::Timeout);
  CHECK(rig.time.now_us() - before >= 20000);
  rig.set(Fd::DpDphySym32Status_SatUpdatePending, 0, 1);
  // Refusals: more than 64 slots, an encoder the part lacks, five channels.
  rig.mmio.clear_log();
  const AmdDisplayHpoVcSlots full[2] = {{0, 40}, {1, 25}};
  CHECK(rig.link.set_slots(1, ArrayView<const AmdDisplayHpoVcSlots>(full, 2), true) == S::BadArgument);
  const AmdDisplayHpoVcSlots alien[1] = {{4, 1}};
  CHECK(rig.link.set_slots(1, ArrayView<const AmdDisplayHpoVcSlots>(alien, 1), true) == S::BadArgument);
  const AmdDisplayHpoVcSlots five[5] = {{0, 1}, {1, 1}, {2, 1}, {3, 1}, {0, 1}};
  CHECK(rig.link.set_slots(1, ArrayView<const AmdDisplayHpoVcSlots>(five, 5), true) == S::BadArgument);
  CHECK(rig.mmio.writes().empty());

  // VC rate of stream encoder 3: VC_RATE_CNTL3 = VC_RATE_CNTL0 + 3 dwords.
  CHECK(rig.link.set_vc_rate(1, 3, AmdDisplayHpoVcRate{29, 0x123456}) == S::Ok);
  const uint64_t rate3 = rig.at(R::DpDphySym32VcRateCntl0, 1) + 12;
  CHECK(rig.get_at(rate3, Fd::DpDphySym32VcRateCntl0_StreamVcRateX) == 29 && rig.get_at(rate3, Fd::DpDphySym32VcRateCntl0_StreamVcRateY) == 0x123456);
  CHECK(rig.link.set_vc_rate(1, 0, AmdDisplayHpoVcRate{128, 0}) == S::BadArgument);   // X is 7 bits
  CHECK(rig.link.set_vc_rate(1, 0, AmdDisplayHpoVcRate{1, 1u << 25}) == S::BadArgument);
  CHECK(rig.link.set_vc_rate(1, 4, AmdDisplayHpoVcRate{1, 0}) == S::BadArgument);
  rig.set(Fd::DpDphySym32Status_RateUpdatePending, 1, 1);
  CHECK(rig.link.set_vc_rate(1, 0, AmdDisplayHpoVcRate{1, 0}) == S::Timeout);
}

void test_dp_alt_mode() {
  Rig rig(ip(3, 2, 0));
  bool alt = false;
  CHECK(rig.link.dp_alt_mode(1, &alt) == S::Ok && alt);
  rig.set(Fd::RdpcsPhyCntl6_RdpcsPhyDpaltDisable, 1, 1);
  CHECK(rig.link.dp_alt_mode(1, &alt) == S::Ok && !alt);
  CHECK(rig.link.dp_alt_mode(9, &alt) == S::MissingRegister);
}

// --- Stream encoder -----------------------------------------------------------------------------------------------------------------

void test_stream_enable() {
  Rig rig(ip(3, 1, 2));
  rig.follow(Fd::DpSym32EncControl_DpSym32EncReset, Fd::DpSym32EncControl_DpSym32EncResetDone, 2);
  CHECK(rig.stream.enable(2, 1) == S::Ok);
  CHECK(rig.get(Fd::DpStreamEncClockControl_DpStreamEncClockEn, 2) == 1);
  CHECK(rig.get(Fd::DpSym32EncControl_DpSym32EncEnable, 2) == 1 && rig.get(Fd::DpSym32EncControl_DpSym32EncReset, 2) == 0);
  CHECK(rig.get(Fd::DpStreamMapperControl_DpStreamLinkTarget, 2) == 1);
  const auto control = rig.mmio.writes_to(rig.at(R::DpSym32EncControl, 2));
  CHECK(control.size() == 3);
  CHECK(rig.mmio.writes().front().offset == rig.at(R::DpStreamEncClockControl, 2));
  CHECK(rig.mmio.writes().back().offset == rig.at(R::DpStreamMapperControl, 2));
  // Without RESET_DONE: Timeout, the encoder not enabled.
  Rig stuck(ip(3, 1, 2));
  CHECK(stuck.stream.enable(0, 0) == S::Timeout && stuck.get(Fd::DpSym32EncControl_DpSym32EncEnable) == 0);
  CHECK(rig.stream.enable(0, 2) == S::BadArgument);   // two HPO link encoders
  CHECK(rig.stream.enable(4, 0) == S::BadArgument);
  // Disable: encoder, then clock.
  rig.mmio.clear_log();
  CHECK(rig.stream.disable(2) == S::Ok);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::DpSym32EncControl, 2), rig.at(R::DpStreamEncClockControl, 2)}));
}

void test_stream_blanking() {
  Rig rig(ip(3, 2, 0));
  rig.follow(Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoReset, Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoResetDone, 1);
  rig.follow(Fd::DpStreamEncRampFifo_FifoReset, Fd::DpStreamEncRampFifo_FifoResetDone, 1);
  CHECK(rig.stream.unblank(1, 3, true) == S::Ok);
  CHECK(rig.get(Fd::DpStreamEncInputMuxControl_DpStreamEncInputMuxPixelStreamSourceSel, 1) == 3);
  CHECK(rig.get(Fd::DpSym32EncVidStreamControl_VidStreamEnable, 1) == 1 && rig.get(Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoEnable, 1) == 1);
  CHECK(rig.get(Fd::DpSym32EncVidCrcControl_CrcEnable, 1) == 1 && rig.get(Fd::DpStreamEncRampFifo_FifoEnable, 1) == 1);
  CHECK(rig.get(Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoReset, 1) == 0 && rig.get(Fd::DpStreamEncRampFifo_FifoReset, 1) == 0);
  // Order: mux, stream enable, pixel FIFO reset pulse and enable, ramp FIFO reset pulse, CRC, ramp FIFO enable.
  const uint64_t fifo = rig.at(R::DpSym32EncVidFifoControl, 1), ramp = rig.at(R::DpStreamEncRampFifo, 1);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::DpStreamEncInputMuxControl, 1), rig.at(R::DpSym32EncVidStreamControl, 1), fifo, fifo, fifo,
                                                ramp, ramp, rig.at(R::DpSym32EncVidCrcControl, 1), ramp}));
  // Without CRC no CRC write.
  rig.mmio.clear_log();
  CHECK(rig.stream.unblank(1, 3, false) == S::Ok && rig.mmio.writes_to(rig.at(R::DpSym32EncVidCrcControl, 1)).empty());
  CHECK(rig.stream.unblank(1, 8, false) == S::BadArgument);
  // A FIFO that never reports its reset: Timeout.
  Rig stuck(ip(3, 2, 0));
  CHECK(stuck.stream.unblank(0, 0, false) == S::Timeout && stuck.get(Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoEnable) == 0);

  // Blank: stream off, status 0, then SDP, the pixel FIFO and the ramp FIFO off.
  rig.set(Fd::DpSym32EncSdpControl_SdpStreamEnable, 1, 1);
  rig.mmio.clear_log();
  CHECK(rig.stream.blank(1) == S::Ok);
  CHECK(rig.get(Fd::DpSym32EncVidStreamControl_VidStreamEnable, 1) == 0 && rig.get(Fd::DpSym32EncSdpControl_SdpStreamEnable, 1) == 0);
  CHECK(rig.get(Fd::DpSym32EncVidFifoControl_PixelToSymbolFifoEnable, 1) == 0 && rig.get(Fd::DpStreamEncRampFifo_FifoEnable, 1) == 0);
  CHECK(rig.written() == std::vector<uint64_t>({rig.at(R::DpSym32EncVidStreamControl, 1), rig.at(R::DpSym32EncSdpControl, 1), fifo, ramp}));
  // The stream never stops: Timeout after 10 us x 5000, the rest still done.
  rig.set(Fd::DpSym32EncVidStreamControl_VidStreamStatus, 1, 1);
  rig.set(Fd::DpStreamEncRampFifo_FifoEnable, 1, 1);
  const uint64_t before = rig.time.now_us();
  CHECK(rig.stream.blank(1) == S::Timeout);
  CHECK(rig.time.now_us() - before >= 50000 && rig.get(Fd::DpStreamEncRampFifo_FifoEnable, 1) == 0);
}

void test_stream_format_msa() {
  Rig rig(ip(3, 1, 4));
  AmdDisplayHpoPixelFormat format;
  format.encoding = AmdDisplayDpEncoding::YCbCr420;
  format.bpc = 10;
  CHECK(rig.stream.set_pixel_format(0, format, false) == S::Ok);
  CHECK(rig.get(Fd::DpSym32EncVidPixelFormat_UncompressedPixelEncoding) == 2 && rig.get(Fd::DpSym32EncVidPixelFormat_UncompressedComponentDepth) == 2);
  CHECK(rig.get(Fd::DpSym32EncVidPixelFormat_PixelEncodingType) == 0);
  CHECK(rig.get(Fd::DpSym32EncVidPixelFormatDoubleBufferControl_PixelFormatDoubleBufferEnable) == 0);
  format.encoding = AmdDisplayDpEncoding::YOnly;
  format.bpc = 6;
  format.dsc = true;
  CHECK(rig.stream.set_pixel_format(0, format, true) == S::Ok);
  CHECK(rig.get(Fd::DpSym32EncVidPixelFormat_UncompressedPixelEncoding) == 3 && rig.get(Fd::DpSym32EncVidPixelFormat_UncompressedComponentDepth) == 0);
  CHECK(rig.get(Fd::DpSym32EncVidPixelFormat_PixelEncodingType) == 1);
  CHECK(rig.get(Fd::DpSym32EncVidPixelFormatDoubleBufferControl_PixelFormatDoubleBufferEnable) == 1 &&
        rig.get(Fd::DpSym32EncVidMsaDoubleBufferControl_MsaDoubleBufferEnable) == 1);
  format.encoding = AmdDisplayDpEncoding::YCbCr422;
  format.bpc = 16;
  CHECK(rig.stream.set_pixel_format(0, format, false) == S::BadArgument);
  format.bpc = 12;
  CHECK(rig.stream.set_pixel_format(0, format, false) == S::Ok && rig.get(Fd::DpSym32EncVidPixelFormat_UncompressedPixelEncoding) == 1);

  // MSA of 1920x1080 at 148.5 MHz (CEA): Hstart 192, Vstart 41, the clock 0x08D9EE20 Hz.
  AmdDisplayTiming t;
  t.h_total = 2200; t.h_active = 1920; t.h_front_porch = 88; t.h_sync_width = 44;
  t.v_total = 1125; t.v_active = 1080; t.v_front_porch = 4; t.v_sync_width = 5;
  AmdDisplayDpStreamAttributes attributes;
  attributes.timing = t;
  attributes.bpc = 10;
  uint8_t misc0 = 0, misc1 = 0;
  CHECK(amd_display_hpo_misc(attributes, &misc0, &misc1) == S::Ok && misc0 == 0x40 && misc1 == 0);
  AmdDisplayHpoMsa msa;
  CHECK(amd_display_hpo_msa(t, 148500000, misc0, misc1, &msa) == S::Ok);
  CHECK(msa.words[0] == 0 && msa.words[1] == 0 && msa.words[2] == 0x08000000);
  CHECK(msa.words[3] == (0x08u | 0x00u << 8 | 0x07u << 16 | 0xD9u << 24));
  CHECK(msa.words[4] == (0x98u | 0xC0u << 8 | 0x80u << 16 | 0xEEu << 24));
  CHECK(msa.words[5] == (0x04u | 0x00u << 8 | 0x04u << 16 | 0x20u << 24));
  CHECK(msa.words[6] == (0x65u | 0x29u << 8 | 0x38u << 16 | 0x40u << 24));
  CHECK(msa.words[7] == 0 && msa.words[8] == (44u | 5u << 8));
  // Negative syncs, Y-only MISC1, a long sync.
  t.h_sync_negative = true;
  t.v_sync_negative = true;
  t.h_sync_width = 0x101;
  t.h_front_porch = 8;
  attributes.encoding = AmdDisplayDpEncoding::YOnly;
  CHECK(amd_display_hpo_misc(attributes, &misc0, &misc1) == S::Ok && misc1 == 0x80);
  CHECK(amd_display_hpo_msa(t, 148500000, misc0, misc1, &msa) == S::Ok);
  CHECK(msa.words[7] == (0x81u | 0x80u << 8 | 0x80u << 24) && msa.words[8] == (0x01u | 5u << 8));
  // Written at VID_PIXEL_FORMAT + 1 .. + 9.
  CHECK(rig.stream.set_msa(2, msa) == S::Ok);
  const uint64_t pf = rig.at(R::DpSym32EncVidPixelFormat, 2);
  for (uint32_t k = 0; k < 9; ++k) CHECK(rig.mmio.peek(pf + 4 * (1 + k)) == msa.words[k]);
  // The MSA sits before HBLANK_CONTROL: the last word is the dword just under it.
  CHECK(pf + 4 * 10 == rig.at(R::DpSym32EncHblankControl, 2));
  // Refusals.
  t.interlaced = true;
  CHECK(amd_display_hpo_msa(t, 148500000, 0, 0, &msa) == S::BadArgument);
  t.interlaced = false;
  t.h_sync_width = 0x8000;
  CHECK(amd_display_hpo_msa(t, 148500000, 0, 0, &msa) == S::BadArgument);
  t.h_sync_width = 44;
  CHECK(amd_display_hpo_msa(t, uint64_t(1) << 48, 0, 0, &msa) == S::BadArgument);
  t.h_front_porch = 300;
  CHECK(amd_display_hpo_msa(t, 148500000, 0, 0, &msa) == S::BadArgument);   // the porches do not fit the total
  // Hblank width.
  CHECK(rig.stream.set_hblank_width(1, 65) == S::Ok && rig.get(Fd::DpSym32EncHblankControl_HblankMinimumSymbolWidth, 1) == 65);
  CHECK(rig.stream.set_hblank_width(1, 0x10000) == S::BadArgument);
}

void test_stream_packets() {
  // DCN 3.1.2: stream encoder 0's VPG is instance 6 (0x3651, inside DP_STREAM_ENC0's block), encoder 3's is 9.
  Rig rig(ip(3, 1, 2));
  uint32_t vpg = 0;
  CHECK(rig.stream.vpg_instance(0, &vpg) == S::Ok && vpg == 6);
  CHECK(rig.stream.vpg_instance(3, &vpg) == S::Ok && vpg == 9);
  CHECK(rig.at(R::VpgGenericPacketAccessCtrl, 6) > rig.at(R::DpStreamEncClockControl, 0) &&
        rig.at(R::VpgGenericPacketAccessCtrl, 6) < rig.at(R::DpStreamEncClockControl, 1));
  Rig r60(ip(6, 0, 0));
  CHECK(r60.stream.vpg_instance(1, &vpg) == S::Ok && vpg == 6);   // DCN 6.0: VPG 5..8 belong to the HPO encoders

  AmdDisplayHpoPackets packets;
  packets.packets.vsc.valid = true;
  packets.packets.vsc.header[1] = 0x07;
  packets.packets.vsc.payload[0] = 0xAB;
  packets.packets.hdr_static.valid = true;
  packets.packets.adaptive_sync.valid = true;
  packets.adaptive_sync_line = 0x123;
  const uint64_t gsp0 = rig.at(R::DpSym32EncSdpGspControl0, 1);
  rig.mmio.poke(gsp0 + 8, rig.map.field(Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable).mask());   // SPD was on
  CHECK(rig.stream.set_packets(1, packets) == S::Ok);
  const Fd cont = Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable;
  CHECK(rig.get_at(gsp0, cont) == 1 && rig.get_at(gsp0 + 8, cont) == 0 && rig.get_at(gsp0 + 12, cont) == 1);
  CHECK(rig.get_at(gsp0 + 20, cont) == 1 && rig.get_at(gsp0 + 20, Fd::DpSym32EncSdpGspControl0_GspSofReference) == 1);
  CHECK(rig.get_at(gsp0 + 20, Fd::DpSym32EncSdpGspControl0_GspTransmissionLineNumber) == 0x123);
  CHECK(rig.get(Fd::DpSym32EncSdpControl_SdpStreamEnable, 1) == 1);
  // The VSC went into slot 0 of VPG 7 (encoder 1): index 0, then the header and payload dwords.
  const auto data = rig.mmio.writes_to(rig.at(R::VpgGenericPacketData, 7));
  CHECK(data.size() == 27 && data[0] == 0x0700 && data[1] == 0xAB);   // three packets of nine dwords
  CHECK(rig.get(Fd::VpgGspImmediateUpdateCtrl_VpgGeneric0ImmediateUpdate, 7) == 1 && rig.get(Fd::VpgGspImmediateUpdateCtrl_VpgGeneric5ImmediateUpdate, 7) == 1);
  // The firmware owns HDR: slot 3 untouched.
  rig.mmio.clear_log();
  packets.packets.firmware_owns_hdr = true;
  packets.packets.hdr_static.valid = false;
  CHECK(rig.stream.set_packets(1, packets, false) == S::Ok && rig.get_at(gsp0 + 12, cont) == 1);
  CHECK(rig.mmio.writes_to(gsp0 + 12).empty());
  CHECK(rig.get(Fd::VpgGspFrameUpdateCtrl_VpgGeneric0FrameUpdate, 7) == 1);
  packets.adaptive_sync_line = 0x10000;
  CHECK(rig.stream.set_packets(1, packets) == S::BadArgument);

  // Stop the info packets: slots 0, 2, 3 off; with audio on the SDP stream stays.
  rig.set(Fd::DpSym32EncSdpAudioControl0_AtpEnable, 1, 1);
  CHECK(rig.stream.stop_info_packets(1) == S::Ok);
  CHECK(rig.get_at(gsp0, cont) == 0 && rig.get_at(gsp0 + 12, cont) == 0 && rig.get_at(gsp0 + 20, cont) == 1);
  CHECK(rig.get(Fd::DpSym32EncSdpControl_SdpStreamEnable, 1) == 1);
  rig.set(Fd::DpSym32EncSdpAudioControl0_AtpEnable, 0, 1);
  CHECK(rig.stream.stop_info_packets(1) == S::Ok && rig.get(Fd::DpSym32EncSdpControl_SdpStreamEnable, 1) == 0);
}

void test_stream_pps_audio() {
  Rig rig(ip(3, 5, 0));
  uint8_t pps[AmdDisplayHpoDpStreamEncoder::kPpsBytes];
  for (uint32_t i = 0; i < sizeof(pps); ++i) pps[i] = uint8_t(i);
  CHECK(rig.stream.set_pps(0, ConstByteView(pps, sizeof(pps))) == S::Ok);
  const uint64_t gsp11 = rig.at(R::DpSym32EncSdpGspControl0) + 11 * 4;
  CHECK(rig.get_at(gsp11, Fd::DpSym32EncSdpGspControl0_GspPayloadSize) == 3 && rig.get_at(gsp11, Fd::DpSym32EncSdpGspControl0_GspTransmissionLineNumber) == 2);
  CHECK(rig.get_at(gsp11, Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable) == 1);
  CHECK(rig.get(Fd::DpSym32EncVidVbidControl_Vbid6CompressedstreamFlagLineNumber) == 3 && rig.get(Fd::DpSym32EncSdpControl_SdpStreamEnable) == 1);
  uint32_t vpg = 0;
  CHECK(rig.stream.vpg_instance(0, &vpg) == S::Ok);
  const auto data = rig.mmio.writes_to(rig.at(R::VpgGenericPacketData, vpg));
  CHECK(data.size() == 36 && data[0] == 0x007F1000 && data[1] == 0x03020100 && data[9] == 0x007F1000 && data[10] == 0x23222120);
  const auto index = rig.mmio.writes_to(rig.at(R::VpgGenericPacketAccessCtrl, vpg));
  CHECK(index.size() == 4 && index[0] == 11 * 9 && index[3] == 14 * 9);
  // Continuous transmission comes after the payload is in place.
  CHECK(rig.mmio.writes_to(gsp11).size() == 3);
  CHECK(rig.stream.set_pps(0, ConstByteView(pps, 100)) == S::BadArgument);
  CHECK(rig.stream.set_pps(0, ConstByteView()) == S::Ok);
  CHECK(rig.get_at(gsp11, Fd::DpSym32EncSdpGspControl0_GspVideoContinuousTransmissionEnable) == 0 && rig.get_at(gsp11, Fd::DpSym32EncSdpGspControl0_GspPayloadSize) == 0);

  // Audio on DCN 6.0 (APG clock enable present) and 3.1.2 (absent).
  Rig r60(ip(6, 0, 0));
  CHECK(r60.map.has_field(Fd::DpStreamEncAudioControl_DpStreamEncApgClockEn));
  CHECK(r60.stream.set_audio(2, 4, true) == S::Ok);
  CHECK(r60.get(Fd::DpStreamEncAudioControl_DpStreamEncInputMuxAudioStreamSourceSel, 2) == 4 && r60.get(Fd::DpStreamEncAudioControl_DpStreamEncApgClockEn, 2) == 1);
  CHECK(r60.get(Fd::DpSym32EncSdpAudioControl0_AspEnable, 2) == 1 && r60.get(Fd::DpSym32EncSdpAudioControl0_AtpEnable, 2) == 1 &&
        r60.get(Fd::DpSym32EncSdpAudioControl0_AipEnable, 2) == 1 && r60.get(Fd::DpSym32EncSdpControl_SdpStreamEnable, 2) == 1);
  CHECK(r60.stream.set_audio(2, 0, false) == S::Ok && r60.get(Fd::DpSym32EncSdpAudioControl0_AspEnable, 2) == 0);
  CHECK(r60.get(Fd::DpSym32EncSdpControl_SdpStreamEnable, 2) == 1);   // left to blank()
  CHECK(r60.stream.set_audio(2, 8, true) == S::BadArgument);
  Rig r31(ip(3, 1, 2));
  CHECK(!r31.map.has_field(Fd::DpStreamEncAudioControl_DpStreamEncApgClockEn));
  CHECK(r31.stream.set_audio(0, 1, true) == S::Ok && r31.get(Fd::DpStreamEncAudioControl_DpStreamEncInputMuxAudioStreamSourceSel) == 1);
}

// --- Clocks and OTG mux -------------------------------------------------------------------------------------------------------------

void test_stream_clocks() {
  // DCN 3.1.2: no DTBCLK_P, the per-pipe DPSTREAMCLK enable of the OTG.
  {
    Rig rig(ip(3, 1, 2));
    AmdDisplayPixelClock clock(rig.map, rig.time, rig.id.version);
    AmdDisplayHpoStreamClocks stream;
    stream.otg = 2;
    stream.stream_encoder = 1;
    stream.phy = 3;
    stream.dtbclk.pixel_khz = 594000;
    stream.dtbclk.dtbclk_khz = 600000;
    rig.set(Fd::OtgPixelRateCntl_Dtbclkdto0EnableStatus, 1, 2);
    CHECK(amd_display_hpo_enable_stream_clocks(clock, rig.map, rig.id, stream) == S::Ok);
    CHECK(rig.get(Fd::DpstreamclkCntl_DpstreamclkPipe2En) == 1);
    CHECK(rig.get(Fd::Symclk32SeCntl_Symclk32Se1En) == 1 && rig.get(Fd::Symclk32SeCntl_Symclk32Se1SrcSel) == 3);
    CHECK(rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 2) == 1);
    // Yellow Carp B0: PHY D uses PHYD32CLK G.
    AmdDisplayIdentity b0 = rig.id;
    b0.yellow_carp_b0 = true;
    CHECK(amd_display_hpo_enable_stream_clocks(clock, rig.map, b0, stream) == S::Ok && rig.get(Fd::Symclk32SeCntl_Symclk32Se1SrcSel) == 6);
    CHECK(amd_display_hpo_disable_stream_clocks(clock, rig.map, rig.id, stream) == S::Ok);
    CHECK(rig.get(Fd::Symclk32SeCntl_Symclk32Se1En) == 0 && rig.get(Fd::Symclk32SeCntl_Symclk32Se1SrcSel) == 0);
    CHECK(rig.get(Fd::DpstreamclkCntl_DpstreamclkPipe2En) == 0 && rig.get(Fd::OtgPixelRateCntl_DtbclkDto0Enable, 2) == 0);
    stream.phy = 7;
    CHECK(amd_display_hpo_enable_stream_clocks(clock, rig.map, rig.id, stream) == S::BadArgument);
  }
  uint32_t index = 0;
  AmdDisplayIdentity b0 = ip(3, 1, 2);
  b0.yellow_carp_b0 = true;
  CHECK(amd_display_phyd32clk_index(b0, 2, &index) && index == 5);
  CHECK(amd_display_phyd32clk_index(b0, 4, &index) && index == 4);
  CHECK(amd_display_phyd32clk_index(ip(3, 1, 2), 2, &index) && index == 2);
  // DCN 3.1.4: DTBCLK_P first, then DPSTREAMCLK<encoder> on the OTG.
  {
    Rig rig(ip(3, 1, 4));
    AmdDisplayPixelClock clock(rig.map, rig.time, rig.id.version);
    AmdDisplayHpoStreamClocks stream;
    stream.otg = 1;
    stream.stream_encoder = 3;
    stream.phy = 0;
    stream.dtbclk.pixel_khz = 297000;
    stream.dtbclk.dtbclk_khz = 600000;
    rig.set(Fd::OtgPixelRateCntl_Dtbclkdto0EnableStatus, 1, 1);
    CHECK(amd_display_hpo_enable_stream_clocks(clock, rig.map, rig.id, stream) == S::Ok);
    CHECK(rig.get(Fd::DtbclkPCntl_DtbclkP1En) == 1 && rig.get(Fd::DtbclkPCntl_DtbclkP1SrcSel) == 0);
    CHECK(rig.get(Fd::DpstreamclkCntl_Dpstreamclk3En) == 1 && rig.get(Fd::DpstreamclkCntl_Dpstreamclk3SrcSel) == 1);
    CHECK(rig.get(Fd::Symclk32SeCntl_Symclk32Se3En) == 1 && rig.get(Fd::Symclk32SeCntl_Symclk32Se3SrcSel) == 0);
    const uint64_t dtbclk_p = rig.at(R::DtbclkPCntl), dpstream = rig.at(R::DpstreamclkCntl);
    uint64_t first_p = ~uint64_t{0}, first_stream = ~uint64_t{0};
    for (uint64_t i = 0; i < rig.mmio.writes().size(); ++i) {
      if (rig.mmio.writes()[i].offset == dtbclk_p && first_p == ~uint64_t{0}) first_p = i;
      if (rig.mmio.writes()[i].offset == dpstream && first_stream == ~uint64_t{0}) first_stream = i;
    }
    CHECK(first_p < first_stream);
  }
  // Before DCN 3.1: not supported.
  Rig r30(ip(3, 0, 0));
  AmdDisplayPixelClock c30(r30.map, r30.time, r30.id.version);
  CHECK(amd_display_hpo_enable_stream_clocks(c30, r30.map, r30.id, AmdDisplayHpoStreamClocks{}) == S::NotSupported);
}

void test_otg_output() {
  Rig r31(ip(3, 1, 2));
  CHECK(amd_display_set_otg_output(r31.map, r31.id.version, 1, AmdDisplayOtgOutput::HpoDp) == S::Ok && r31.get(Fd::OtgControl_OtgOutMux, 1) == 2);
  CHECK(amd_display_set_otg_output(r31.map, r31.id.version, 1, AmdDisplayOtgOutput::HpoFrl) == S::Ok && r31.get(Fd::OtgControl_OtgOutMux, 1) == 1);
  CHECK(amd_display_set_otg_output(r31.map, r31.id.version, 1, AmdDisplayOtgOutput::Dio) == S::Ok && r31.get(Fd::OtgControl_OtgOutMux, 1) == 0);
  CHECK(amd_display_set_otg_output(r31.map, r31.id.version, 9, AmdDisplayOtgOutput::Dio) == S::MissingRegister);
  Rig r401(ip(4, 1, 0));
  CHECK(amd_display_set_otg_output(r401.map, r401.id.version, 0, AmdDisplayOtgOutput::HpoFrl) == S::Ok && r401.get(Fd::OtgControl_OtgOutMux) == 2);
  Rig r30(ip(3, 0, 0));
  CHECK(amd_display_set_otg_output(r30.map, r30.id.version, 0, AmdDisplayOtgOutput::HpoFrl) == S::Ok && r30.get(Fd::OtgControl_OtgOutMux) == 1);
  CHECK(amd_display_set_otg_output(r30.map, r30.id.version, 0, AmdDisplayOtgOutput::HpoDp) == S::NotSupported);
  Rig r301(ip(3, 0, 1));
  CHECK(amd_display_set_otg_output(r301.map, r301.id.version, 0, AmdDisplayOtgOutput::HpoFrl) == S::NotSupported);
  Rig r20(ip(2, 0, 0));
  CHECK(amd_display_set_otg_output(r20.map, r20.id.version, 0, AmdDisplayOtgOutput::HpoDp) == S::NotSupported);
}

// --- Payload allocation ---------------------------------------------------------------------------------------------------------------

struct PayloadRig {
  Rig rig{ip(3, 1, 2)};
  FakeDpSink sink;
  uint32_t act_after = 3;   // reads of 0x2C0 after the table update before ACT is reported handled
  uint32_t act_reads = 0;
  bool table_updates = true;
  PayloadRig() {
    sink.set(0x202, 0x77);
    sink.set(0x203, 0x77);
    sink.set(0x204, 0x01);
    sink.on_write = [this](uint32_t address, const std::vector<uint8_t>& data) {
      if (address == kAmdDisplayDpcdPayloadTableUpdateStatus && !data.empty() && (data[0] & 1)) sink.set(0x2C0, 0);   // write 1 clears
      if (address == kAmdDisplayDpcdPayloadAllocateSet && table_updates) sink.set(0x2C0, 0x01);
    };
    sink.before_read = [this](uint32_t address, size_t) {
      if (address != kAmdDisplayDpcdPayloadTableUpdateStatus || !(sink.get(0x2C0) & 1)) return;
      if (rig.mmio.writes_to(rig.at(R::DpDphySym32SatUpdate, 0)).empty()) return;   // ACT only after the source table
      if (++act_reads >= act_after) sink.set(0x2C0, 0x03);
    };
  }
  AmdDisplayHpoPayload payload(uint64_t stream_kbps) {
    AmdDisplayHpoPayload p;
    p.link = 0;
    p.stream_encoder = 1;
    p.lanes = 4;
    const bool ok = amd_display_hpo_slots(stream_kbps, amd_display_uhbr_bandwidth_kbps(kAmdDisplayUhbr10, 4), &p.slots) == S::Ok;
    CHECK(ok);
    return p;
  }
};

void test_payload() {
  {
    PayloadRig p;
    const AmdDisplayHpoPayload payload = p.payload(17820000);
    CHECK(amd_display_hpo_allocate_sst_payload(p.rig.link, p.sink, p.rig.time, payload) == S::Ok);
    // DPCD: clear the status, then VC 1 from slot 0 with 30 slots in one write.
    CHECK(p.sink.writes().size() == 2 && p.sink.writes()[0].address == 0x2C0 && p.sink.writes()[0].data == std::vector<uint8_t>({1}));
    CHECK(p.sink.writes()[1].address == 0x1C0 && p.sink.writes()[1].data == std::vector<uint8_t>({1, 0, 30}));
    // The source table at ACT, then the VC rate of stream encoder 1.
    const uint64_t vc0 = p.rig.at(R::DpDphySym32SatVc0, 0);
    CHECK(p.rig.get_at(vc0, Fd::DpDphySym32SatVc0_SatStreamSource) == 1 && p.rig.get_at(vc0, Fd::DpDphySym32SatVc0_SatSlotCount) == 30);
    CHECK(p.rig.get(Fd::DpDphySym32SatUpdate_SatUpdate) == 1);
    const uint64_t rate1 = p.rig.at(R::DpDphySym32VcRateCntl0, 0) + 4;
    CHECK(p.rig.get_at(rate1, Fd::DpDphySym32VcRateCntl0_StreamVcRateX) == 29);
    CHECK(p.rig.get_at(rate1, Fd::DpDphySym32VcRateCntl0_StreamVcRateY) == amd_display_hpo_vc_rate(payload.slots).y);
    CHECK(p.rig.time.total_delay_us() >= 2 * 5000);   // two 5 ms waits before ACT
  }
  {
    PayloadRig p;   // the sink never confirms the table: Timeout after 30 polls, no source change
    p.table_updates = false;
    const uint64_t before = p.rig.time.now_us();
    CHECK(amd_display_hpo_allocate_sst_payload(p.rig.link, p.sink, p.rig.time, p.payload(17820000)) == S::Timeout);
    CHECK(p.rig.time.now_us() - before >= 30 * 5000 && p.rig.mmio.writes().empty());
  }
  {
    PayloadRig p;   // ACT never handled: Timeout, no VC rate
    p.act_after = 1000;
    CHECK(amd_display_hpo_allocate_sst_payload(p.rig.link, p.sink, p.rig.time, p.payload(17820000)) == S::Timeout);
    CHECK(p.rig.mmio.writes_to(p.rig.at(R::DpDphySym32VcRateCntl0, 0) + 4).empty());
  }
  {
    PayloadRig p;   // lane 2 loses symbol lock while waiting for ACT: Failed
    p.act_after = 1000;
    p.sink.set(0x203, 0x73);
    CHECK(amd_display_hpo_allocate_sst_payload(p.rig.link, p.sink, p.rig.time, p.payload(17820000)) == S::Failed);
    PayloadRig q;   // interlane alignment lost
    q.act_after = 1000;
    q.sink.set(0x204, 0x00);
    CHECK(amd_display_hpo_allocate_sst_payload(q.rig.link, q.sink, q.rig.time, q.payload(17820000)) == S::Failed);
    PayloadRig two;   // a two-lane link ignores lanes 2 and 3
    two.sink.set(0x203, 0x00);
    AmdDisplayHpoPayload payload = two.payload(17820000);
    payload.lanes = 2;
    CHECK(amd_display_hpo_allocate_sst_payload(two.rig.link, two.sink, two.rig.time, payload) == S::Ok);
  }
  {
    PayloadRig p;   // AUX failure
    p.sink.set_failing(true);
    CHECK(amd_display_hpo_allocate_sst_payload(p.rig.link, p.sink, p.rig.time, p.payload(17820000)) == S::Failed);
    AmdDisplayHpoPayload bad = p.payload(17820000);
    bad.lanes = 3;
    CHECK(amd_display_hpo_allocate_sst_payload(p.rig.link, p.sink, p.rig.time, bad) == S::BadArgument);
    bad.lanes = 4;
    bad.slots.count = 0;
    CHECK(amd_display_hpo_allocate_sst_payload(p.rig.link, p.sink, p.rig.time, bad) == S::BadArgument);
  }
}

}  // namespace

int main() {
  test_register_placement();
  test_bandwidth();
  test_link_enable();
  test_link_patterns();
  test_link_slots();
  test_dp_alt_mode();
  test_stream_enable();
  test_stream_blanking();
  test_stream_format_msa();
  test_stream_packets();
  test_stream_pps_audio();
  test_stream_clocks();
  test_otg_output();
  test_payload();
  if (g_failed) {
    printf("AmdDisplayHpoDpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdDisplayHpoDpTest: all passed\n");
  return 0;
}
