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

// DBUF slices, pipe ranges and MBUS (document 12.9.5, 7.1 steps 7-10) and PM demand (15.4) against register models: the slice tables
// row by row, joining, the proportional pipe ranges with the per-MBUS numbering, the DBOX credit table, ABOX credits, BW buddy page masks
// and their workaround table, MBUS_CTL join/un-join, the MDCLK/CDCLK ratio, slice power with a slice that does not follow, and the PM
// demand protocol: field layouts per version, caps, write-only-if-changed, busy and in-flight waits, a punit that never answers,
// the maximum before an update, Wa_14016740474, a device that reads all-ones.
#include <stdint.h>
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDbuf.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPmDemand.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Pm = IntelDisplaySklPmDemand;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0, Stepping stepping = Stepping{}) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, stepping, &info);
  CHECK(ok);
  return info;
}

constexpr uint8_t A = 1, B = 2, C = 4, D = 8;

void test_slice_tables() {
  const DisplayInfo skl = info_for(0x1916, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12);
  const DisplayInfo adlp = info_for(0x46A6, 13), dg2 = info_for(0x56A0, 13), mtl = info_for(0x7D41, 14);
  CHECK(dbuf_pipe_slices(skl, A | B | C, false, kPipeC) == kDbufS1);
  CHECK(dbuf_pipe_slices(skl, A, false, kPipeB) == 0);
  // Version 11.
  CHECK(dbuf_pipe_slices(icl, A | B, false, kPipeA) == kDbufS1 && dbuf_pipe_slices(icl, A | B, false, kPipeB) == kDbufS2);
  CHECK(dbuf_pipe_slices(icl, A | B | C, false, kPipeB) == kDbufS1 && dbuf_pipe_slices(icl, A | B | C, false, kPipeC) == kDbufS2);
  CHECK(dbuf_pipe_slices(icl, C, false, kPipeC) == kDbufS2);
  // Version 12.
  CHECK(dbuf_pipe_slices(tgl, A, false, kPipeA) == (kDbufS1 | kDbufS2));
  CHECK(dbuf_pipe_slices(tgl, A | B, false, kPipeA) == kDbufS2 && dbuf_pipe_slices(tgl, A | B, false, kPipeB) == kDbufS1);
  CHECK(dbuf_pipe_slices(tgl, C | D, false, kPipeC) == kDbufS1 && dbuf_pipe_slices(tgl, C | D, false, kPipeD) == kDbufS2);
  CHECK(dbuf_pipe_slices(tgl, A | C | D, false, kPipeD) == kDbufS2);
  // Version 13+ except DG2 (and 14).
  for (const DisplayInfo* info : {&adlp, &mtl}) {
    CHECK(dbuf_pipe_slices(*info, A, true, kPipeA) == 0xF && dbuf_pipe_slices(*info, B, true, kPipeB) == 0xF);
    CHECK(dbuf_pipe_slices(*info, A, false, kPipeA) == (kDbufS1 | kDbufS2));
    CHECK(dbuf_pipe_slices(*info, B, false, kPipeB) == (kDbufS3 | kDbufS4));
    CHECK(dbuf_pipe_slices(*info, A | B | C | D, false, kPipeD) == (kDbufS1 | kDbufS2));
    CHECK(dbuf_pipe_slices(*info, A | B, true, kPipeA) == 0);   // joining exists for one pipe only
    CHECK(dbuf_mbus_join_wanted(*info, A) && dbuf_mbus_join_wanted(*info, B) && !dbuf_mbus_join_wanted(*info, C));
    CHECK(!dbuf_mbus_join_wanted(*info, A | B));
  }
  // DG2.
  CHECK(!dbuf_mbus_join_wanted(dg2, A));
  CHECK(dbuf_pipe_slices(dg2, C | D, false, kPipeC) == kDbufS3 && dbuf_pipe_slices(dg2, C | D, false, kPipeD) == kDbufS4);
  CHECK(dbuf_pipe_slices(dg2, A | B | C | D, false, kPipeB) == kDbufS2);
  CHECK(dbuf_slices_needed(dg2, A | B, false) == (kDbufS1 | kDbufS2));
  CHECK(dbuf_slices_needed(dg2, 0, false) == kDbufS1);
  CHECK(!dbuf_mbus_join_wanted(tgl, A));
}

void test_pipe_ranges() {
  const DisplayInfo skl = info_for(0x1916, 9), tgl = info_for(0x9A49, 12), adlp = info_for(0x46A6, 13), dg2 = info_for(0x56A0, 13);
  const uint16_t widths[4] = {1920, 3840, 1920, 1920};
  DdbRange r;
  // Skylake: one slice of 892 blocks shared by A and B (1:2).
  CHECK(dbuf_pipe_range(skl, A | B, false, widths, kPipeA, &r) && r.start == 0 && r.end == 297);
  CHECK(dbuf_pipe_range(skl, A | B, false, widths, kPipeB, &r) && r.start == 297 && r.end == 892);
  // Tiger Lake ABC: A and B share S1 (1:2), C has S2.
  CHECK(dbuf_slice_blocks(tgl) == 1024);
  CHECK(dbuf_pipe_range(tgl, A | B | C, false, widths, kPipeA, &r) && r.start == 0 && r.end == 341);
  CHECK(dbuf_pipe_range(tgl, A | B | C, false, widths, kPipeB, &r) && r.start == 341 && r.end == 1024);
  CHECK(dbuf_pipe_range(tgl, A | B | C, false, widths, kPipeC, &r) && r.start == 1024 && r.end == 2048);
  // ADL-P: pipe B on S3+S4 counts from the start of S3 without joining; with joining A has everything.
  CHECK(dbuf_pipe_range(adlp, A | B, false, widths, kPipeB, &r) && r.start == 0 && r.end == 2048);
  CHECK(dbuf_pipe_range(adlp, A, true, widths, kPipeA, &r) && r.start == 0 && r.end == 4096);
  // DG2 CD: C on S3, D on S4, both in the second MBUS's numbering.
  CHECK(dbuf_pipe_range(dg2, C | D, false, widths, kPipeD, &r) && r.start == 1024 && r.end == 2048);
  // Failures: inactive pipe, a zero weight.
  CHECK(!dbuf_pipe_range(tgl, A, false, widths, kPipeB, &r));
  const uint16_t zero[4] = {0, 0, 0, 0};
  CHECK(!dbuf_pipe_range(tgl, A, false, zero, kPipeA, &r));
}

void test_dbox_values() {
  const DisplayInfo skl = info_for(0x1916, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12), adlp = info_for(0x46A6, 13);
  const DisplayInfo mtl = info_for(0x7D41, 14), lnl = info_for(0x64A0, 20);
  const uint32_t b2b = (16u << 20) | (1u << 17) | (1u << 16);
  CHECK(dbuf_dbox_value(skl, A, false, kPipeA) == 0);
  CHECK(dbuf_dbox_value(icl, A, false, kPipeA) == (2u | (8u << 8) | (1u << 14)));
  CHECK(dbuf_dbox_value(tgl, A, false, kPipeA) == (2u | (12u << 8) | (2u << 14) | b2b));
  CHECK(dbuf_dbox_value(adlp, A, false, kPipeA) == (4u | (8u << 8) | (2u << 14) | b2b));
  CHECK(dbuf_dbox_value(adlp, A, true, kPipeA) == (6u | (8u << 8) | (2u << 14) | b2b));
  CHECK(mtl.version == 14 && mtl.release == 0);
  CHECK(dbuf_dbox_value(mtl, A, true, kPipeA) == (12u | (2u << 5) | (10u << 8) | reg::kMbusDboxBw8creditsMtl | b2b));
  CHECK(dbuf_dbox_value(mtl, A | D, false, kPipeA) == (8u | (2u << 5) | (10u << 8) | reg::kMbusDboxBw4creditsMtl | b2b));
  CHECK(dbuf_dbox_value(mtl, A | B, false, kPipeB) == (8u | (2u << 5) | (10u << 8) | reg::kMbusDboxBw8creditsMtl | b2b));
  CHECK(dbuf_dbox_value(lnl, A, false, kPipeA) == (8u | (2u << 5) | (10u << 8) | b2b));
  // Written for every active pipe.
  RegisterModel r("display", 0x200000);
  FakeDriverTime time;
  IntelDisplaySklDbuf dbuf(r, time, tgl);
  dbuf.program_dbox(A | C, false);
  CHECK(r.wrote_exactly({{reg::PipeMbusDboxCtl(kPipeA), dbuf_dbox_value(tgl, A | C, false, kPipeA)},
                         {reg::PipeMbusDboxCtl(kPipeC), dbuf_dbox_value(tgl, A | C, false, kPipeC)}}));
}

void test_slice_power_and_init() {
  const DisplayInfo tgl = info_for(0x9A49, 12);
  RegisterModel r("display", 0x200000);
  FakeDriverTime time;
  bool s2_stuck = false;
  for (uint32_t s = 0; s < 2; ++s) {
    const uint32_t offset = reg::DbufCtlS(s);
    r.define(offset).on_write([&, offset, s](uint64_t v) {
      const bool on = (v >> 31) & 1u;
      if (s == 1 && s2_stuck) return;
      r.poke(offset, (v & ~(1u << 30)) | (on ? 1u << 30 : 0u));
    });
  }
  IntelDisplaySklDbuf dbuf(r, time, tgl);
  CHECK(dbuf.set_slices(kDbufS1) == DbufStatus::Ok);
  CHECK(dbuf.enabled_slices() == kDbufS1);
  CHECK(time.total_delay_us() == 2 * IntelDisplaySklDbuf::kSlicePowerUs);
  CHECK(dbuf.set_slices(kDbufS1 | kDbufS2) == DbufStatus::Ok && dbuf.enabled_slices() == 3);
  s2_stuck = true;
  CHECK(dbuf.set_slices(kDbufS1) == DbufStatus::PowerTimeout);
  // Trackers (version 12): 8 in [23:19] of both slices, the rest kept.
  r.clear_log();
  dbuf.init_trackers();
  CHECK((r.peek(reg::DbufCtlS(0)) & 0xF80000u) == (8u << 19) && (r.peek(reg::DbufCtlS(0)) & (1u << 31)));
  CHECK(r.writes_to(reg::DbufCtlS(1)).size() == 1);
  // ABOX credits on Tiger Lake: ABOX0, 1 and 2.
  r.poke(reg::MbusAboxCtl(1), 0xFFFFFFFFu);
  dbuf.init_abox_credits();
  const uint32_t credits = 16u | (16u << 8) | (1u << 16) | (1u << 20);
  CHECK(r.peek(reg::MbusAboxCtl(0)) == credits && r.peek(reg::MbusAboxCtl(2)) == credits);
  CHECK(r.peek(reg::MbusAboxCtl(1)) == (0xFFFFFFFFu & ~0x3F1F1Fu) + credits);
  CHECK(dbuf_abox_credit_mask(info_for(0x8A52, 11)) == 1 && dbuf_abox_credit_mask(info_for(0x56A0, 13)) == 3);
  CHECK(dbuf_abox_credit_mask(info_for(0x46A6, 13)) == 0 && dbuf_abox_credit_mask(info_for(0x7D41, 14)) == 0);
  CHECK(dbuf_abox_credit_mask(info_for(0x1916, 9)) == 0);
  // Skylake: no trackers.
  RegisterModel skl_r("display", 0x200000);
  IntelDisplaySklDbuf skl(skl_r, time, info_for(0x1916, 9));
  skl.init_trackers();
  skl.init_abox_credits();
  CHECK(skl_r.write_count() == 0);
  // Dead device.
  r.set_dead(true);
  CHECK(dbuf.set_slices(kDbufS1) == DbufStatus::DeviceNotAnswering);
  CHECK(dbuf.enabled_slices() == 0);
}

void test_bw_buddy() {
  const DisplayInfo tgl = info_for(0x9A49, 12), adls = info_for(0xA780, 12), adlp = info_for(0x46A6, 13), dg2 = info_for(0x56A0, 13);
  const DisplayInfo lnl = info_for(0x64A0, 20);
  CHECK(dbuf_bw_buddy_page_mask(tgl, DramType::Ddr4, 1) == 0xF && dbuf_bw_buddy_page_mask(tgl, DramType::Lpddr4, 2) == 0x1C);
  CHECK(dbuf_bw_buddy_page_mask(tgl, DramType::Ddr4, 2) == 0x1F && dbuf_bw_buddy_page_mask(tgl, DramType::Ddr5, 2) == 0x1E);
  CHECK(dbuf_bw_buddy_page_mask(tgl, DramType::Lpddr5, 4) == 0x38 && dbuf_bw_buddy_page_mask(tgl, DramType::Lpddr4, 1) == 0);
  CHECK(dbuf_bw_buddy_page_mask(adls, DramType::Lpddr4, 1) == 0x1 && dbuf_bw_buddy_page_mask(adls, DramType::Ddr5, 2) == 0x3);
  CHECK(dbuf_bw_buddy_page_mask(adls, DramType::Lpddr4, 4) == 0);
  CHECK(dbuf_bw_buddy_mask(dg2) == 0 && dbuf_bw_buddy_mask(tgl) == 0x6 && dbuf_bw_buddy_mask(adlp) == 0x3);
  CHECK(dbuf_bw_buddy_mask(info_for(0x4905, 12)) == 0x6 && dbuf_bw_buddy_mask(info_for(0x8A52, 11)) == 0);
  FakeDriverTime time;
  {
    RegisterModel r("display", 0x200000);
    IntelDisplaySklDbuf dbuf(r, time, tgl);
    CHECK(dbuf.program_bw_buddy(DramType::Ddr4, 2) == DbufStatus::Ok);
    CHECK(r.wrote_exactly({{reg::BwBuddyPageMask(1), 0x1F}, {reg::BwBuddyCtl(1), 8u << 16}, {reg::BwBuddyPageMask(2), 0x1F}, {reg::BwBuddyCtl(2), 8u << 16}}));
    r.clear_log();
    CHECK(dbuf.program_bw_buddy(DramType::Lpddr4, 1) == DbufStatus::Ok);
    CHECK(r.wrote_exactly({{reg::BwBuddyCtl(1), (1u << 31) | (8u << 16)}, {reg::BwBuddyCtl(2), (1u << 31) | (8u << 16)}}));
  }
  {
    RegisterModel r("display", 0x200000);
    IntelDisplaySklDbuf dbuf(r, time, adlp);
    CHECK(dbuf.program_bw_buddy(DramType::Lpddr5, 4) == DbufStatus::Ok);
    CHECK(r.wrote_exactly({{0x45134, 0x38}, {0x45144, 0x38}}));   // no TLB timer on 13
  }
  {
    RegisterModel r("display", 0x200000);
    IntelDisplaySklDbuf dbuf(r, time, lnl);
    CHECK(dbuf.program_bw_buddy(DramType::Gddr, 2) == DbufStatus::Ok);
    CHECK(r.write_count() == 0);   // version 20+: nothing written for an unknown configuration
    IntelDisplaySklDbuf dg2_dbuf(r, time, dg2);
    CHECK(dg2_dbuf.program_bw_buddy(DramType::Ddr4, 2) == DbufStatus::NotSupported);
  }
}

void test_mbus() {
  FakeDriverTime time;
  RegisterModel r("display", 0x200000);
  const DisplayInfo adlp = info_for(0x46A6, 13);
  IntelDisplaySklDbuf dbuf(r, time, adlp);
  r.poke(reg::kMbusCtl, 0x2000);   // another field: kept
  dbuf.mbus_join(kPipeB);
  CHECK(r.peek(reg::kMbusCtl) == ((1u << 31) | (1u << 30) | (1u << 26) | 0x2000u));
  dbuf.mbus_join(0xFF);
  CHECK(r.peek(reg::kMbusCtl) == ((1u << 31) | (1u << 30) | (7u << 26) | 0x2000u));
  dbuf.mbus_unjoin();
  CHECK(r.peek(reg::kMbusCtl) == ((7u << 26) | 0x2000u));
  CHECK(dbuf.program_mdclk_ratio(1000, 500, false) == DbufStatus::NotSupported);   // version 13
  // Lunar Lake: ratio ceil(652800 / 307200) = 3 -> throttle 2 in [15:13]; tracker 3*2-1 = 5 in [18:16] when joined.
  RegisterModel lr("display", 0x200000);
  const DisplayInfo lnl = info_for(0x64A0, 20);
  IntelDisplaySklDbuf ldbuf(lr, time, lnl);
  CHECK(ldbuf.program_mdclk_ratio(652800, 307200, true) == DbufStatus::Ok);
  CHECK(lr.peek(reg::kMbusCtl) == (2u << 13));
  for (uint32_t s = 0; s < lnl.dbuf_slices; ++s) CHECK(lr.peek(reg::DbufCtlS(s)) == (5u << 16));
  CHECK(ldbuf.program_mdclk_ratio(652800, 50000, true) == DbufStatus::OutOfRange);   // ratio 14: does not fit
  CHECK(ldbuf.program_mdclk_ratio(652800, 0, true) == DbufStatus::NotSupported);
  // Nova Lake: the wider fields.
  RegisterModel nr("display", 0x200000);
  IntelDisplaySklDbuf ndbuf(nr, time, info_for(0xD750, 35));
  CHECK(ndbuf.program_mdclk_ratio(652800, 50000, false) == DbufStatus::Ok);
  CHECK(nr.peek(reg::kMbusCtl) == (13u << 13) && nr.peek(reg::DbufCtlS(0)) == (13u << 16));
}

// ---------------------------------------------------------------- PM demand

struct Punit {
  RegisterModel r{"display", 0x200000};
  bool answers = true;
  Punit() {
    r.define(Pm::kRequest1).on_write([this](uint64_t v) {
      if ((v & Pm::kRequestEnable) && answers) r.poke(Pm::kRequest1, v & ~uint64_t(Pm::kRequestEnable));
    });
  }
};

void test_pm_demand_encoding() {
  const DisplayInfo mtl = info_for(0x7D41, 14), ptl = info_for(0xB080, 30);
  CHECK(ptl.version == 30);
  PmDemandState s;
  s.qclk_gv_bw_mbs = 0x1234;
  s.voltage_index = 3;
  s.active_pipes = 4;
  s.active_dbufs = 4;
  s.active_phys = 9;
  s.cdclk_mhz = 652;
  s.ddiclk_mhz = 0x900;
  uint32_t r0 = 0, r1 = 0;
  pm_demand_encode(mtl, s, &r0, &r1);
  CHECK(r0 == ((0x1234u << 16) | (3u << 12) | (3u << 6) | (3u << 4) | 7u));
  CHECK(r1 == ((652u << 20) | (0x7FFu << 8) | (7u << 4) | 7u));
  const PmDemandState back = pm_demand_decode(mtl, r0, r1);
  CHECK(back.active_pipes == 3 && back.active_dbufs == 3 && back.active_phys == 7 && back.plls == 7 && back.cdclk_mhz == 652);
  pm_demand_encode(ptl, s, &r0, &r1);
  CHECK(r0 == ((0x1234u << 16) | (3u << 12) | (4u << 4) | 7u));   // pipes [7:4], no DBUF field
  CHECK(r1 == ((652u << 20) | (0x7FFu << 8) | 7u));                // no scaler field
  s.active_phys = 2;
  pm_demand_encode(mtl, s, &r0, &r1);
  CHECK((r1 & 7u) == 3u);   // PLLs = PHYs + 1
  PmDemandState a, b;
  a.cdclk_mhz = 300;
  b.cdclk_mhz = 600;
  a.active_pipes = 2;
  CHECK(pm_demand_max(a, b).cdclk_mhz == 600 && pm_demand_max(a, b).active_pipes == 2);
}

void test_pm_demand_protocol() {
  const DisplayInfo mtl = info_for(0x7D41, 14);
  Punit punit;
  FakeDriverTime time;
  IntelDisplaySklPmDemand pm(punit.r, time, mtl);
  PmDemandState s;
  s.active_pipes = 1;
  s.cdclk_mhz = 480;
  CHECK(pm.program(s) == PmDemandStatus::Ok);
  uint32_t r0 = 0, r1 = 0;
  pm_demand_encode(mtl, s, &r0, &r1);
  CHECK(punit.r.wrote_exactly({{Pm::kRequest0, r0}, {Pm::kRequest1, r1}, {Pm::kRequest1, r1 | Pm::kRequestEnable}}));
  // The same state again: only the request.
  punit.r.clear_log();
  CHECK(pm.program(s) == PmDemandStatus::Ok);
  CHECK(punit.r.wrote_exactly({{Pm::kRequest1, r1 | Pm::kRequestEnable}}));
  // Before an update: the maximum of old and new.
  PmDemandState high = s;
  high.cdclk_mhz = 652;
  high.active_pipes = 0;
  CHECK(pm.pre_update(s, high, true) == PmDemandStatus::Ok);
  CHECK(pm.hardware_state().cdclk_mhz == 652 && pm.hardware_state().active_pipes == 1);
  CHECK(pm.post_update(high, true) == PmDemandStatus::Ok);
  CHECK(pm.hardware_state().active_pipes == 0);
  // Unserialised: the hardware state counts too.
  PmDemandState low;
  low.cdclk_mhz = 300;
  CHECK(pm.post_update(low, false) == PmDemandStatus::Ok);
  CHECK(pm.hardware_state().cdclk_mhz == 652);
  // Previous request still in flight (REQUEST(1) [31]) or GEN12_DCPR_STATUS_1 [26]: Busy after 10 ms, nothing written.
  punit.r.poke(Pm::kDcprStatus1, Pm::kInFlight);
  punit.r.clear_log();
  const uint64_t before = time.now_us();
  CHECK(pm.program(s) == PmDemandStatus::Busy);
  CHECK(time.now_us() - before >= Pm::kTimeoutUs && punit.r.write_count() == 0);
  punit.r.poke(Pm::kDcprStatus1, 0);
  // No answer.
  punit.answers = false;
  CHECK(pm.program(s) == PmDemandStatus::NoResponse);
  CHECK(pm.program(s) == PmDemandStatus::Busy);   // and the next one finds it busy
  punit.answers = true;
  punit.r.poke(Pm::kRequest1, 0);
  // Dead.
  punit.r.set_dead(true);
  CHECK(pm.program(s) == PmDemandStatus::DeviceNotAnswering);
  // Below version 14.
  RegisterModel r("display", 0x200000);
  IntelDisplaySklPmDemand old(r, time, info_for(0x46A6, 13));
  CHECK(old.program(s) == PmDemandStatus::NotSupported && old.init(1) == PmDemandStatus::NotSupported);
  CHECK(r.write_count() == 0);
}

void test_pm_demand_init() {
  FakeDriverTime time;
  {
    Punit punit;
    IntelDisplaySklPmDemand pm(punit.r, time, info_for(0x7D41, 14, 0, step('B', 0)));
    CHECK(pm.init(kDbufS1 | kDbufS2) == PmDemandStatus::Ok);
    CHECK(punit.r.wrote_exactly({{Pm::kChickenDcpr3, Pm::kRspTimeoutDisable}, {Pm::kRequest0, 2u << 4}, {Pm::kRequest1, Pm::kRequestEnable}}));
  }
  {
    Punit punit;
    IntelDisplaySklPmDemand pm(punit.r, time, info_for(0x7D41, 14, 0, step('C', 0)));
    CHECK(pm.init(0xF) == PmDemandStatus::Ok);
    CHECK(punit.r.wrote_exactly({{Pm::kRequest0, 3u << 4}, {Pm::kRequest1, Pm::kRequestEnable}}));   // capped at 3, no workaround
  }
  {
    Punit punit;
    IntelDisplaySklPmDemand pm(punit.r, time, info_for(0xB080, 30));
    CHECK(pm.init(0xF) == PmDemandStatus::Ok);
    CHECK(punit.r.write_count() == 0);
  }
  {
    Punit punit;
    punit.answers = false;
    IntelDisplaySklPmDemand pm(punit.r, time, info_for(0x64A0, 20));
    CHECK(pm.init(1) == PmDemandStatus::NoResponse);
  }
}

}  // namespace

int main() {
  test_slice_tables();
  test_pipe_ranges();
  test_dbox_values();
  test_slice_power_and_init();
  test_bw_buddy();
  test_mbus();
  test_pm_demand_encoding();
  test_pm_demand_protocol();
  test_pm_demand_init();
  if (g_failed) {
    printf("IntelDisplaySklDbufTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDbufTest: all passed\n");
  return 0;
}
