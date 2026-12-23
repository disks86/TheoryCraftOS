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

// Forcewake and register access of the Intel memory-and-submission unit (MemoryAndSubmission.md 6.1 to 6.4) against tests/FakeIntelMemGt.hpp.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelMemGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_mem;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelMemGt;
using Mode = FakeIntelMemGt::Mode;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint16_t kRender = fwtable::kRender, kGt = fwtable::kGt, kMedia = fwtable::kMedia;

IntelMemForcewake::Config config(Platform platform, bool media_gt = false, MediaEngineMask engines = {0xFF, 0x0F}) {
  IntelMemForcewake::Config c;
  c.device = make_device(platform);
  c.media_gt = media_gt;
  c.engines = engines;
  return c;
}

void gen9_wells(FakeIntelMemGt& gt, Mode render = Mode::Follow) {
  gt.add_well(0xa188, 0x130044);
  gt.add_well(0xa278, 0xd84, render);
  gt.add_well(0xa270, 0xd88);
}

std::vector<uint64_t> writes(FakeIntelMemGt& gt, uint64_t offset) { return gt.regs.writes_to(offset); }

void test_gen9_wake_and_hold() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gen9_wells(gt);
  IntelMemForcewake fw(gt.regs, time, config(Platform::Skylake));
  CHECK(fw.scheme() == ForcewakeScheme::Gen9);
  CHECK(fw.domains() == (kGt | kRender | kMedia));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0xa278, 0xffff0000}, {0xa188, 0xffff0000}, {0xa270, 0xffff0000}}));
  gt.regs.clear_log();

  CHECK(fw.get(kRender) == ForcewakeStatus::Ok);
  // 6.2: wait for the acknowledge to read clear, request, wait for it to read set. Nothing else is written.
  CHECK(gt.regs.wrote_exactly({{0xa278, 0x00010001}}));
  const auto acc = gt.regs.accesses();
  CHECK(acc.size() == 3 && !acc[0].write && acc[0].offset == 0xd84 && acc[1].write && !acc[2].write && acc[2].offset == 0xd84);
  CHECK(gt.kernel_bit(0xa278));
  CHECK(fw.users(Domain::Render) == 1 && fw.awake() == kRender);

  // A second user does not touch the hardware.
  CHECK(fw.get(kRender) == ForcewakeStatus::Ok);
  CHECK(gt.regs.write_count() == 1 && fw.users(Domain::Render) == 2);
  fw.put(kRender);
  fw.put(kRender);
  // The well is held 1 ms after the last user.
  CHECK(fw.awake() == kRender && gt.kernel_bit(0xa278));
  time.advance(999);
  fw.release_idle();
  CHECK(fw.awake() == kRender);
  time.advance(1);
  fw.release_idle();
  CHECK(fw.awake() == 0 && !gt.kernel_bit(0xa278));
  CHECK(writes(gt, 0xa278).back() == 0x00010000);
  // A user within the hold reuses the awake well.
  CHECK(fw.get(kRender | kGt) == ForcewakeStatus::Ok);
  fw.put(kRender | kGt);
  gt.regs.clear_log();
  CHECK(fw.get(kRender) == ForcewakeStatus::Ok);
  CHECK(gt.regs.write_count() == 0);
  fw.put_now(kRender);
  CHECK(gt.regs.wrote_exactly({{0xa278, 0x00010000}}));
  CHECK(gt.well(0xa278).wakes == 2 && gt.well(0xa188).wakes == 1);
  // Unknown or extra bits: wells the platform lacks are ignored; a mask of only absent wells is refused.
  CHECK(fw.get(fwtable::vdbox(0)) == ForcewakeStatus::NoDomain);
  CHECK(fw.get(fwtable::kAll) == ForcewakeStatus::Ok);
  CHECK(fw.awake() == (kGt | kRender | kMedia));
  fw.put_now(fwtable::kAll);
  CHECK(fw.awake() == 0);
  CHECK(gt.regs.violations().empty());
}

void test_gen9_fallback() {
  // The acknowledge change is lost until the fallback bit is pulsed.
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gen9_wells(gt, Mode::LostAck);
  IntelMemForcewake fw(gt.regs, time, config(Platform::KabyLake));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  gt.regs.clear_log();
  CHECK(fw.get(kRender) == ForcewakeStatus::Ok);
  CHECK(fw.fallback_wakes() == 1 && fw.failed_wakes() == 0);
  CHECK(writes(gt, 0xa278) == (std::vector<uint64_t>{0x00010001, 0x80008000, 0x80000000}));
  CHECK(time.total_delay_us() >= 50'000 + 10);   // the 50 ms of step 3, then the 10 us x pass of the first pass
  CHECK(gt.kernel_bit(0xa278) && (gt.requested(0xa278) & 0x8000) == 0);
  fw.put_now(kRender);

  // The acknowledge never comes: ten fallback passes, one last wait, the request withdrawn, nothing held.
  FakeIntelMemGt never;
  FakeDriverTime t2;
  gen9_wells(never, Mode::Never);
  IntelMemForcewake fw2(never.regs, t2, config(Platform::Skylake));
  CHECK(fw2.reset() == ForcewakeStatus::Ok);
  never.regs.clear_log();
  CHECK(fw2.get(kGt | kRender) == ForcewakeStatus::Timeout);
  const auto w = writes(never, 0xa278);
  CHECK(w.size() == 1 + 2 * IntelMemForcewake::kFallbackPasses + 1);
  CHECK(w.front() == 0x00010001 && w.back() == 0x00010000);
  for (uint32_t i = 0; i < IntelMemForcewake::kFallbackPasses; ++i) CHECK(w[1 + 2 * i] == 0x80008000 && w[2 + 2 * i] == 0x80000000);
  CHECK(!never.kernel_bit(0xa278));
  // The GT well (taken first, in bit order after render) was never asked for: render is bit 0 and failed first.
  CHECK(fw2.awake() == 0 && fw2.users(Domain::Gt) == 0 && fw2.users(Domain::Render) == 0);
  CHECK(fw2.failed_wakes() == 1);
  // 50 ms (step 3) + 10 x (2 x 50 ms of the fallback waits + 10 us x pass) + 50 ms (last wait); the fallback bit itself follows, so its
  // waits end at once: what is spent is step 3 and the last wait, plus the pass delays.
  CHECK(t2.total_delay_us() >= 100'000 + 550);
}

void test_failure_keeps_earlier_wells_counted_right() {
  // GT (bit 1) wakes, then media (bit 2) fails: GT's reference from this call is dropped again and it goes to sleep after its hold.
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gt.add_well(0xa188, 0x130044);
  gt.add_well(0xa278, 0xd84);
  gt.add_well(0xa270, 0xd88, Mode::Never);
  IntelMemForcewake fw(gt.regs, time, config(Platform::Skylake));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  CHECK(fw.get(kGt | kMedia) == ForcewakeStatus::Timeout);
  CHECK(fw.users(Domain::Gt) == 0 && fw.users(Domain::Media) == 0);
  CHECK((fw.awake() & kMedia) == 0);
  time.advance(IntelMemForcewake::kHoldUs);
  fw.release_idle();
  CHECK(fw.awake() == 0 && !gt.kernel_bit(0xa188));
}

void test_pre_gen9_no_fallback_and_thread_status() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gt.add_well(0xa188, 0x130044, Mode::Never);
  IntelMemForcewake fw(gt.regs, time, config(Platform::Haswell));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  CHECK(gt.regs.wrote_exactly({{0xa188, 0xffff0000}}));
  gt.regs.clear_log();
  CHECK(fw.get(kRender) == ForcewakeStatus::Timeout);
  CHECK(gt.regs.wrote_exactly({{0xa188, 0x00010001}, {0xa188, 0x00010000}}));   // no fallback before gen 9
  CHECK(time.total_delay_us() >= 50'000 && time.total_delay_us() < 51'000);

  // The thread status reads busy for a few reads after the wake: the wake waits for it (6.2 step 5).
  FakeIntelMemGt ok;
  FakeDriverTime t2;
  ok.add_well(0xa188, 0x130044);
  ok.thread_busy_reads = 3;
  IntelMemForcewake fw2(ok.regs, t2, config(Platform::Broadwell));
  CHECK(fw2.reset() == ForcewakeStatus::Ok);
  CHECK(fw2.get(kRender) == ForcewakeStatus::Ok);
  CHECK(ok.regs.read_count(0x13805c) == 4);
  fw2.put_now(kRender);
  // Busy for longer than 5 ms: the wake fails and is withdrawn.
  ok.thread_busy_reads = 1'000'000;
  ok.regs.clear_log();
  CHECK(fw2.get(kRender) == ForcewakeStatus::Timeout);
  CHECK(ok.regs.writes_to(0xa188).back() == 0x00010000 && !ok.kernel_bit(0xa188));
  // Valleyview has no thread-status wait.
  FakeIntelMemGt vlv;
  FakeDriverTime t3;
  vlv.add_well(0x1300b0, 0x1300b4);
  vlv.add_well(0x1300b8, 0x1300bc);
  vlv.thread_busy_reads = 1'000'000;
  IntelMemForcewake fw3(vlv.regs, t3, config(Platform::Valleyview));
  CHECK(fw3.domains() == (kRender | kMedia));
  CHECK(fw3.reset() == ForcewakeStatus::Ok);
  CHECK(fw3.get(kRender | kMedia) == ForcewakeStatus::Ok);
  CHECK(vlv.regs.read_count(0x13805c) == 0);
  CHECK(vlv.kernel_bit(0x1300b0) && vlv.kernel_bit(0x1300b8));
}

void test_stuck_ack_step1() {
  // The kernel acknowledge never clears: step 1 times out, the fallback runs for it, the wake goes on and succeeds.
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gen9_wells(gt, Mode::StuckSet);
  IntelMemForcewake fw(gt.regs, time, config(Platform::Skylake));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  CHECK(fw.get(kRender) == ForcewakeStatus::Ok);
  CHECK(fw.fallback_wakes() == 1);
  const auto w = writes(gt, 0xa278);
  CHECK(w.back() == 0x00010001 && w[1] == 0x80008000);
}

void test_reset_forms_and_dead() {
  {  // Sandy Bridge: a plain 0
    FakeIntelMemGt gt;
    FakeDriverTime time;
    gt.add_well(0xa18c, 0x130090);
    IntelMemForcewake fw(gt.regs, time, config(Platform::SandyBridge));
    gt.set_requested(0xa18c, 1);
    CHECK(fw.reset() == ForcewakeStatus::Ok);
    CHECK(gt.regs.wrote_exactly({{0xa18c, 0}}));
    CHECK(!gt.kernel_bit(0xa18c));
    CHECK(fw.get(kRender) == ForcewakeStatus::Ok);
    CHECK(gt.regs.writes_to(0xa18c).back() == 0x00010001);
  }
  {  // gen 12: 0xefff0000, one per well that exists (fused video wells left out)
    FakeIntelMemGt gt;
    FakeDriverTime time;
    gt.add_well(0xa188, 0x130044);
    gt.add_well(0xa278, 0xd84);
    gt.add_well(0xa540, 0xd50);
    gt.add_well(0xa548, 0xd58);
    gt.add_well(0xa560, 0xd70);
    IntelMemForcewake fw(gt.regs, time, config(Platform::TigerLake, false, {0x05, 0x01}));
    CHECK(fw.domains() == (kRender | kGt | fwtable::vdbox(0) | fwtable::vdbox(2) | fwtable::vebox(0)));
    ForcewakeRegisters r;
    CHECK(fw.registers_of(Domain::Vdbox2, &r) && r.request == 0xa548 && r.ack == 0xd58);
    CHECK(!fw.registers_of(Domain::Vdbox1, &r) && !fw.registers_of(Domain::Media, &r));
    CHECK(fw.reset() == ForcewakeStatus::Ok);
    CHECK(gt.regs.wrote_exactly({{0xa278, 0xefff0000}, {0xa188, 0xefff0000}, {0xa540, 0xefff0000}, {0xa548, 0xefff0000}, {0xa560, 0xefff0000}}));
    CHECK(fw.get(fwtable::vdbox(2)) == ForcewakeStatus::Ok && gt.kernel_bit(0xa548));
  }
  {  // gen 11 uses the gen 6 value
    FakeIntelMemGt gt;
    FakeDriverTime time;
    gt.add_well(0xa188, 0x130044);
    gt.add_well(0xa278, 0xd84);
    IntelMemForcewake fw(gt.regs, time, config(Platform::IceLake, false, {0, 0}));
    CHECK(fw.reset() == ForcewakeStatus::Ok);
    CHECK(gt.regs.wrote_exactly({{0xa278, 0xffff0000}, {0xa188, 0xffff0000}}));
  }
  {  // a device that does not answer
    FakeIntelMemGt gt;
    FakeDriverTime time;
    gen9_wells(gt);
    IntelMemForcewake fw(gt.regs, time, config(Platform::Skylake));
    gt.regs.set_dead(true);
    CHECK(fw.reset() == ForcewakeStatus::Dead);
    CHECK(fw.get(kRender) == ForcewakeStatus::Dead);
    CHECK(fw.awake() == 0 && fw.users(Domain::Render) == 0);
    CHECK(time.total_delay_us() == 0);   // all-ones ends the wait at once
  }
  {  // gen 2 to 5: no wells, everything is a no-op
    FakeIntelMemGt gt;
    FakeDriverTime time;
    IntelMemForcewake fw(gt.regs, time, config(Platform::Ironlake));
    CHECK(fw.domains() == 0 && fw.reset() == ForcewakeStatus::Ok && fw.get(fwtable::kAll) == ForcewakeStatus::Ok);
    CHECK(gt.regs.write_count() == 0);
  }
}

void test_ivy_bridge_probe() {
  for (bool enabled : {true, false}) {
    FakeIntelMemGt gt;
    FakeDriverTime time;
    gt.add_well(0xa18c, 0x130090);
    gt.add_well(0xa188, 0x130040, enabled ? Mode::Follow : Mode::Never);
    gt.mt_enabled = enabled;
    IntelMemForcewake fw(gt.regs, time, config(Platform::IvyBridge));
    CHECK(fw.reset() == ForcewakeStatus::Ok);
    CHECK(gt.regs.wrote_in_order({{0xa188, 0xffff0000}, {0xa18c, 0}, {0xa188, 0x00010001}, {0xa188, 0x00010000}}));
    CHECK(gt.regs.read_count(0xa180) == 2);
    CHECK(fw.ivb_fell_back() == !enabled);
    ForcewakeRegisters r;
    CHECK(fw.registers_of(Domain::Render, &r));
    CHECK(enabled ? (r.request == 0xa188 && r.ack == 0x130040) : (r.request == 0xa18c && r.ack == 0x130090));
    gt.regs.clear_log();
    CHECK(fw.get(kRender) == ForcewakeStatus::Ok);
    CHECK(gt.regs.wrote_exactly({{enabled ? 0xa188u : 0xa18cu, 0x00010001}}));
  }
  {  // MT acknowledged but ECOBUS bit 5 clear: still the Sandy Bridge pair
    FakeIntelMemGt gt;
    FakeDriverTime time;
    gt.add_well(0xa18c, 0x130090);
    gt.add_well(0xa188, 0x130040);
    gt.mt_enabled = false;
    IntelMemForcewake fw(gt.regs, time, config(Platform::IvyBridge));
    CHECK(fw.reset() == ForcewakeStatus::Ok && fw.ivb_fell_back() && !gt.kernel_bit(0xa188));
  }
}

void test_meteor_lake_gts() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gt.add_well(0xa188, 0xdfc);
  gt.add_well(0xa278, 0xd84);
  IntelMemForcewake primary(gt.regs, time, config(Platform::MeteorLake));
  CHECK(primary.domains() == (kGt | kRender));
  ForcewakeRegisters r;
  CHECK(primary.registers_of(Domain::Gt, &r) && r.request == 0xa188 && r.ack == 0xdfc);
  gt.add_well(0x380000 + 0xa188, 0x380000 + 0xdfc);
  gt.add_well(0x380000 + 0xa540, 0x380000 + 0xd50);
  gt.add_well(0x380000 + 0xa560, 0x380000 + 0xd70);
  gt.add_well(0x380000 + 0xa618, 0x380000 + 0xdf8);
  IntelMemForcewake media(gt.regs, time, config(Platform::MeteorLake, true, {0x01, 0x01}));
  CHECK(media.domains() == (kGt | fwtable::vdbox(0) | fwtable::vebox(0) | fwtable::kGsc));
  CHECK(media.registers_of(Domain::Gsc, &r) && r.request == 0x38a618 && r.ack == 0x380df8);
  CHECK(!media.registers_of(Domain::Render, &r));
  CHECK(primary.reset() == ForcewakeStatus::Ok && media.reset() == ForcewakeStatus::Ok);
  CHECK(gt.regs.writes_to(0x38a188).back() == 0xefff0000);
  CHECK(media.get(fwtable::kGsc | kGt) == ForcewakeStatus::Ok);
  CHECK(gt.kernel_bit(0x38a618) && gt.kernel_bit(0x38a188) && !gt.kernel_bit(0xa188));
}

void test_uncore_lookup() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gen9_wells(gt);
  IntelMemForcewake fw(gt.regs, time, config(Platform::Skylake));
  IntelMemUncore uncore(gt.regs, time, fw, make_device(Platform::Skylake));
  CHECK(fw.reset() == ForcewakeStatus::Ok && uncore.start());
  CHECK(uncore.read_domains(0x2034) == kRender);
  CHECK(uncore.write_domains(0x2030) == 0);          // RING_TAIL of the render engine: shadowed
  CHECK(uncore.read_domains(0x2030) == kRender);     // but a read needs the well
  CHECK(uncore.read_domains(0x44000) == 0);          // outside the looked-up ranges
  CHECK(uncore.read_domains(0x1000) == 0);           // "-" in the table
  CHECK(uncore.read_domains(0x0) == kGt);
  CHECK(uncore.read_domains(0x12034) == kMedia);
  CHECK(uncore.write_domains(0xa008) == 0);          // RPNSWREQ shadowed
  gt.regs.poke(0x2034, 0x1234);
  gt.regs.clear_log();
  uint32_t v = 0;
  CHECK(uncore.read32(0x2034, &v) && v == 0x1234);
  CHECK(gt.regs.wrote_exactly({{0xa278, 0x00010001}}));
  CHECK(fw.awake() == kRender && fw.users(Domain::Render) == 0);
  CHECK(uncore.write32(0x2030, 0x40));
  CHECK(gt.regs.peek(0x2030) == 0x40);
  // A well that cannot be woken: nothing is accessed.
  FakeIntelMemGt bad;
  FakeDriverTime t2;
  gen9_wells(bad, Mode::Never);
  IntelMemForcewake fw2(bad.regs, t2, config(Platform::Skylake));
  IntelMemUncore u2(bad.regs, t2, fw2, make_device(Platform::Skylake));
  CHECK(fw2.reset() == ForcewakeStatus::Ok);
  bad.regs.poke(0x2034, 0x55);
  v = 7;
  CHECK(!u2.read32(0x2034, &v) && v == 7);
  CHECK(bad.regs.read_count(0x2034) == 0);
  CHECK(!u2.write32(0x2240, 1) && bad.regs.writes_to(0x2240).empty());
  CHECK(u2.write32(0x2030, 9) && bad.regs.peek(0x2030) == 9);   // shadowed: no well needed
}

void test_uncore_media_gt_and_tables() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  const IntelMemDevice mtl = make_device(Platform::MeteorLake);
  gt.add_well(0x380000 + 0xa188, 0x380000 + 0xdfc);
  gt.add_well(0x380000 + 0xa540, 0x380000 + 0xd50);
  gt.add_well(0x380000 + 0xa560, 0x380000 + 0xd70);
  gt.add_well(0x380000 + 0xa618, 0x380000 + 0xdf8);
  IntelMemForcewake fw(gt.regs, time, config(Platform::MeteorLake, true, {0x01, 0x01}));
  IntelMemUncore uncore(gt.regs, time, fw, mtl, true);
  CHECK(uncore.bar_offset(0x8000) == 0x388000);
  CHECK(uncore.bar_offset(0x1c0034) == 0x1c0034);   // engine offsets are not moved
  CHECK(uncore.read_domains(0x8000) == kGt);        // 0x381000..0x38817f: GT
  CHECK(uncore.read_domains(0x1c0034) == fwtable::vdbox(0));
  CHECK(uncore.read_domains(0x116004) == fwtable::kGsc);
  CHECK(uncore.write_domains(0x1c0030) == 0);       // a media engine tail: shadowed
  CHECK(uncore.read_domains(0x13200) == fwtable::kAll);   // 0x393200..: ALL
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  uint32_t v = 0;
  CHECK(uncore.read32(0x13200, &v));
  CHECK(fw.awake() == fw.domains());   // ALL is every well this GT has
  CHECK(gt.regs.read_count(0x393200) == 1);
  // Every generated table is sorted and disjoint (the script checks it; this checks the copy that was compiled).
  for (const auto& rows : {ArrayView<const fwtable::Range>(fwtable::kGen6To8), ArrayView<const fwtable::Range>(fwtable::kValleyview),
                           ArrayView<const fwtable::Range>(fwtable::kCherryview), ArrayView<const fwtable::Range>(fwtable::kGen9),
                           ArrayView<const fwtable::Range>(fwtable::kGen11), ArrayView<const fwtable::Range>(fwtable::kGen12),
                           ArrayView<const fwtable::Range>(fwtable::kDg2), ArrayView<const fwtable::Range>(fwtable::kMtlPrimary),
                           ArrayView<const fwtable::Range>(fwtable::kMtlMedia)}) {
    CHECK(!rows.empty());
    for (uint64_t i = 0; i < rows.size(); ++i) {
      CHECK(rows[i].first <= rows[i].last);
      if (i) CHECK(rows[i - 1].last < rows[i].first);
    }
  }
  // Gen 6 to 8: everything below 0x40000 is render.
  FakeIntelMemGt snb;
  FakeDriverTime t2;
  snb.add_well(0xa18c, 0x130090);
  IntelMemForcewake f2(snb.regs, t2, config(Platform::SandyBridge));
  IntelMemUncore u2(snb.regs, t2, f2, make_device(Platform::SandyBridge));
  CHECK(u2.read_domains(0x3fffc) == kRender && u2.read_domains(0x40000) == 0 && u2.write_domains(0x2030) == kRender);
  // A platform with wells and no table in the companion wakes every well.
  FakeIntelMemGt lnl;
  FakeDriverTime t3;
  IntelMemForcewake f3(lnl.regs, t3, config(Platform::LunarLake));
  IntelMemUncore u3(lnl.regs, t3, f3, make_device(Platform::LunarLake));
  CHECK(u3.read_domains(0x2034) == fwtable::kAll && u3.read_domains(0x44000) == 0);
}

void test_gt_fifo_and_ironlake() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gt.add_well(0xa18c, 0x130090);
  gt.regs.poke(0x120000, 0x5);
  IntelMemForcewake fw(gt.regs, time, config(Platform::SandyBridge));
  IntelMemUncore uncore(gt.regs, time, fw, make_device(Platform::SandyBridge));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  CHECK(uncore.start());
  CHECK(gt.regs.writes_to(0x120000) == std::vector<uint64_t>{0x5} && gt.regs.peek(0x120000) == 0);
  // 20 or fewer free entries: wait until there are more.
  gt.fifo_free = 20;
  gt.fifo_rises_after_reads = 3;
  gt.regs.clear_log();
  CHECK(uncore.write32(0x2240, 0x11));
  CHECK(gt.regs.read_count(0x120008) == 4 && gt.regs.peek(0x2240) == 0x11);
  // Never drains: the write is made anyway and reported unconfirmed.
  gt.fifo_free = 3;
  gt.fifo_rises_after_reads = 0;
  const uint64_t before = time.total_delay_us();
  CHECK(!uncore.write32(0x2244, 0x22));
  CHECK(gt.regs.peek(0x2244) == 0x22 && uncore.fifo_timeouts() == 1);
  CHECK(time.total_delay_us() - before >= IntelMemUncore::kGtFifoTimeoutUs);
  // A register outside the wells: no FIFO wait.
  gt.regs.clear_log();
  CHECK(uncore.write32(0x44000, 1) && gt.regs.read_count(0x120008) == 0);
  // Cherryview: no FIFO wait (gen 8), but the stall bits at start.
  FakeIntelMemGt chv;
  FakeDriverTime t2;
  chv.add_well(0x1300b0, 0x1300b4);
  chv.add_well(0x1300b8, 0x1300bc);
  chv.fifo_free = 1;
  IntelMemForcewake f2(chv.regs, t2, config(Platform::Cherryview));
  IntelMemUncore u2(chv.regs, t2, f2, make_device(Platform::Cherryview));
  CHECK(f2.reset() == ForcewakeStatus::Ok && u2.start());
  CHECK((chv.regs.peek(0x120008) & 0x1800) == 0x1800);
  CHECK(u2.write32(0x2240, 1) && u2.fifo_timeouts() == 0);
  // Ironlake: the dummy write precedes every access.
  FakeIntelMemGt ilk;
  FakeDriverTime t3;
  IntelMemForcewake f3(ilk.regs, t3, config(Platform::Ironlake));
  IntelMemUncore u3(ilk.regs, t3, f3, make_device(Platform::Ironlake));
  uint32_t v = 0;
  CHECK(u3.read32(0x2034, &v) && u3.write32(0x2030, 8));
  const auto acc = ilk.regs.accesses();
  CHECK(acc.size() == 4 && acc[0].write && acc[0].offset == 0x209c && acc[0].value == 0 && acc[1].offset == 0x2034 && !acc[1].write);
  CHECK(acc[2].write && acc[2].offset == 0x209c && acc[3].offset == 0x2030 && acc[3].value == 8);
  // Dead GT FIFO at start.
  FakeIntelMemGt dead;
  FakeDriverTime t4;
  IntelMemForcewake f4(dead.regs, t4, config(Platform::IvyBridge));
  IntelMemUncore u4(dead.regs, t4, f4, make_device(Platform::IvyBridge));
  dead.regs.set_dead(true);
  CHECK(!u4.start());
}

void test_read64() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gen9_wells(gt);
  IntelMemForcewake fw(gt.regs, time, config(Platform::Skylake));
  IntelMemUncore uncore(gt.regs, time, fw, make_device(Platform::Skylake));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  // The high half changes between the first two reads: read again.
  gt.regs.define(0x2358).script({0xFFFFFFF0, 0x00000010});
  gt.regs.define(0x235c).script({0x1, 0x2, 0x2});
  uint64_t v = 0;
  CHECK(uncore.read64_2x32(0x2358, &v));
  CHECK(v == 0x0000000200000010ull);
  CHECK(gt.regs.read_count(0x235c) == 3 && gt.regs.read_count(0x2358) == 2);
}

void test_threads() {
  FakeIntelMemGt gt;
  FakeDriverTime time;
  gen9_wells(gt);
  IntelMemForcewake fw(gt.regs, time, config(Platform::Skylake));
  IntelMemUncore uncore(gt.regs, time, fw, make_device(Platform::Skylake));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  std::vector<std::thread> threads;
  int failures = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 500; ++i) {
        uint32_t v = 0;
        const bool ok = (t & 1) ? uncore.read32(0x2034, &v) : uncore.write32(0x12240 + 4 * t, i);
        if (!ok) __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
        if ((i % 50) == 0) fw.release_idle();
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK(failures == 0);
  CHECK(fw.users(Domain::Render) == 0 && fw.users(Domain::Media) == 0);
  time.advance(IntelMemForcewake::kHoldUs);
  fw.release_idle();
  CHECK(fw.awake() == 0 && !gt.kernel_bit(0xa278) && !gt.kernel_bit(0xa270));
  CHECK(gt.regs.violations().empty());
}

}  // namespace

int main() {
  test_gen9_wake_and_hold();
  test_gen9_fallback();
  test_failure_keeps_earlier_wells_counted_right();
  test_pre_gen9_no_fallback_and_thread_status();
  test_stuck_ack_step1();
  test_reset_forms_and_dead();
  test_ivy_bridge_probe();
  test_meteor_lake_gts();
  test_uncore_lookup();
  test_uncore_media_gt_and_tables();
  test_gt_fifo_and_ironlake();
  test_read64();
  test_threads();
  if (g_failed) {
    printf("IntelMemForcewakeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelMemForcewakeTest: all passed\n");
  return 0;
}
