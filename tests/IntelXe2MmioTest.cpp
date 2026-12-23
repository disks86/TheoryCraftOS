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

// Plain register access (Xe2Xe3.md 6.1, workaround 15015404425) and the forcewake wells of both GTs (6.2) against
// tests/FakeIntelXe2Device.hpp.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

Xe2Identity identity_of(uint16_t device, uint32_t graphics, uint32_t media, uint8_t media_rev = 0) {
  Xe2PciId pci{};
  (void)match_pci(kIntelVendor, device, 3, 0, true, &pci);
  Xe2Identity id;
  const IdentifyStatus status = identify(pci, 0, FakeIntelXe2Device::gmd(graphics / 100, graphics % 100, 0),
                                         FakeIntelXe2Device::gmd(media / 100, media % 100, media_rev), &id);
  CHECK(status == IdentifyStatus::Ok);
  return id;
}

void test_workaround_predicate() {
  CHECK(needs_dummy_read_writes(Xe2Platform::LunarLake, kStepC0));
  CHECK(needs_dummy_read_writes(Xe2Platform::PantherLake, kStepA0));
  CHECK(needs_dummy_read_writes(Xe2Platform::PantherLake, 3));
  CHECK(!needs_dummy_read_writes(Xe2Platform::PantherLake, kStepB0));
  CHECK(needs_dummy_read_writes(Xe2Platform::WildcatLake, kStepA0));
  CHECK(!needs_dummy_read_writes(Xe2Platform::Battlemage, kStepA0));
  CHECK(!needs_dummy_read_writes(Xe2Platform::NovaLakeS, kStepA0));
}

void test_dummy_writes_before_every_read() {
  FakeIntelXe2Device dev;
  dev.regs.poke(0x1234, 0xCAFE);
  IntelXe2Mmio mmio(dev.regs, true);
  CHECK(mmio.read32(0x1234) == 0xCAFE);
  CHECK(dev.regs.wrote_exactly({{kDummyRegister, 0}, {kDummyRegister, 0}, {kDummyRegister, 0}, {kDummyRegister, 0}}));
  // The four writes come before the read, and a write is not preceded by any.
  const auto log = dev.regs.accesses();
  CHECK(log.size() == 5 && !log[4].write && log[4].offset == 0x1234);
  dev.regs.clear_log();
  mmio.write32(0x1234, 7);
  CHECK(dev.regs.wrote_exactly({{0x1234, 7}}));
  // Any width.
  dev.regs.clear_log();
  (void)mmio.read(0x1234, 8);
  CHECK(dev.regs.writes_to(kDummyRegister).size() == 4);
  // Off: no dummy writes.
  dev.regs.clear_log();
  mmio.set_dummy_writes(false);
  CHECK(mmio.read32(0x1234) == 7);
  CHECK(dev.regs.write_count() == 0);
  CHECK(!mmio.dummy_writes());
  CHECK(mmio.length() == FakeIntelXe2Device::kBar0Bytes);
}

void test_gt_offset() {
  CHECK(gt_offset(Gt::Media, 0xD8C) == 0x380D8C);
  CHECK(gt_offset(Gt::Media, 0x3FFFF) == 0x3BFFFF);
  CHECK(gt_offset(Gt::Media, 0x40000) == 0x40000);       // not a GT register
  CHECK(gt_offset(Gt::Media, 0x190008) == 0x190008);     // interrupt tree
  CHECK(gt_offset(Gt::Primary, 0xD8C) == 0xD8C);
  FakeIntelXe2Device dev;
  dev.regs.poke(0x380D00, 0x11);
  IntelXe2Mmio mmio(dev.regs, false);
  CHECK(mmio.read_gt(Gt::Media, 0xD00) == 0x11);
  mmio.write_gt(Gt::Media, 0xA188, 5);
  CHECK(dev.regs.wrote_exactly({{0x380000 + 0xA188, 5}}));
}

void test_read64() {
  FakeIntelXe2Device dev;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.poke(0x108100, 0x89ABCDEF);
  dev.regs.poke(0x108104, 0x01234567);
  Read64Result r = mmio.read64_halves(0x108100);
  CHECK(r.consistent && r.value == 0x0123456789ABCDEFull);
  // Upper half, lower, upper: three reads in that order.
  const auto log = dev.regs.accesses();
  CHECK(log.size() == 3 && log[0].offset == 0x108104 && log[1].offset == 0x108100 && log[2].offset == 0x108104);

  // The upper half changes once: the second pass agrees.
  dev.regs.clear_log();
  dev.regs.define(0x108104).script({1, 2, 2});
  r = mmio.read64_halves(0x108100);
  CHECK(r.consistent && (r.value >> 32) == 2);
  CHECK(dev.regs.read_count(0x108104) == 3 && dev.regs.read_count(0x108100) == 2);

  // Never agreeing: at most 5 tries, the last pair is used.
  dev.regs.clear_log();
  dev.regs.define(0x108104).script({10, 11, 12, 13, 14, 15});
  r = mmio.read64_halves(0x108100);
  CHECK(!r.consistent && (r.value >> 32) == 15);
  CHECK(dev.regs.read_count(0x108104) == 6 && dev.regs.read_count(0x108100) == 5);
}

void test_poll_backoff() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  dev.regs.poke(0x100, 0);
  // Becomes ready at the fourth read: waits 10, 20, 40 us.
  dev.regs.define(0x100).script({0, 0, 0, 1});
  uint32_t last = 0;
  CHECK(mmio.wait_for(0x100, 1, 1, time, 1'000, &last) && last == 1);
  CHECK(time.total_delay_us() == 70 && time.delay_count() == 3);

  // Timeout: total bounded by the timeout, each step capped by the time left, one last read after it.
  FakeDriverTime t2;
  dev.regs.clear_log();
  CHECK(!mmio.wait_for(0x100, 2, 2, t2, 1'000, &last));
  CHECK(t2.total_delay_us() == 1'000);   // 10+20+40+80+160+320 = 630, then 370 (the time left)
  CHECK(t2.delay_count() == 7);
  CHECK(dev.regs.read_count(0x100) == 9);   // first read, one after each of 7 delays, the last read

  // Success on the last read counts.
  FakeDriverTime t3;
  dev.regs.clear_log();
  dev.regs.define(0x100).script({0, 0, 0});
  dev.regs.poke(0x100, 0);
  t3.at(25, [&] { dev.regs.poke(0x100, 4); });
  CHECK(mmio.wait_for(0x100, 4, 4, t3, 30, &last) && last == 4);

  // Steps are capped at 100 ms.
  FakeDriverTime t4;
  dev.regs.poke(0x100, 0);
  t4.at(300'000, [&] { dev.regs.poke(0x100, 8); });
  CHECK(mmio.wait_for(0x100, 8, 8, t4, 1'000'000));
  CHECK(t4.total_delay_us() < 400'000);

  // The atomic variant never waits more than 10 us per step.
  FakeDriverTime t5;
  dev.regs.poke(0x100, 0);
  CHECK(!mmio.wait_for_atomic(0x100, 1, 1, t5, 100));
  CHECK(t5.total_delay_us() == 100 && t5.delay_count() == 10);   // ten steps of 10 us
}

void test_forcewake_registers() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  const Xe2Identity id = identity_of(0x64A0, 2004, 2000);
  IntelXe2Forcewake fw(mmio, time, id, media_ip_engines(2000));
  using hardware::intel_mem::ForcewakeRegisters;
  using hardware::intel_mem::domain_bit;
  ForcewakeRegisters r;
  CHECK(fw.gt(Gt::Primary).registers_of(Domain::Gt, &r) && r.request == 0xA188 && r.ack == 0xDFC);
  CHECK(fw.gt(Gt::Primary).registers_of(Domain::Render, &r) && r.request == 0xA278 && r.ack == 0xD84);
  CHECK(!fw.gt(Gt::Primary).registers_of(Domain::Vdbox0, &r));
  CHECK(fw.gt(Gt::Media).registers_of(Domain::Gt, &r) && r.request == 0x38A188 && r.ack == 0x380DFC);
  CHECK(!fw.gt(Gt::Media).registers_of(Domain::Render, &r));
  for (uint32_t n = 0; n < 8; ++n) {
    CHECK(fw.gt(Gt::Media).registers_of(static_cast<Domain>(static_cast<uint32_t>(Domain::Vdbox0) + n), &r));
    CHECK(r.request == 0x380000 + 0xA540 + 4 * n && r.ack == 0x380000 + 0xD50 + 4 * n);
  }
  for (uint32_t n = 0; n < 4; ++n) {
    CHECK(fw.gt(Gt::Media).registers_of(static_cast<Domain>(static_cast<uint32_t>(Domain::Vebox0) + n), &r));
    CHECK(r.request == 0x380000 + 0xA560 + 4 * n && r.ack == 0x380000 + 0xD70 + 4 * n);
  }
  CHECK(fw.gt(Gt::Media).registers_of(Domain::Gsc, &r) && r.request == 0x38A618 && r.ack == 0x380DF8);
  // Engine to well.
  CHECK(engine_domain(EngineId::Ccs2) == domain_bit(Domain::Render));
  CHECK(engine_domain(EngineId::Vcs5) == domain_bit(Domain::Vdbox5));
  CHECK(engine_domain(EngineId::Gsccs0) == domain_bit(Domain::Gsc));
  // Fused-off video engines have no well.
  const EngineMask some = engine_bit(EngineId::Vcs0) | engine_bit(EngineId::Vcs2) | engine_bit(EngineId::Vecs1);
  const auto mask = media_engine_mask(some);
  CHECK(mask.video == 0x05 && mask.video_enhance == 0x02);
  IntelXe2Forcewake fw2(mmio, time, id, some);
  CHECK(!fw2.gt(Gt::Media).registers_of(Domain::Vdbox1, &r));
  CHECK(fw2.gt(Gt::Media).registers_of(Domain::Vdbox2, &r));
}

void test_forcewake_wake_release() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  dev.add_xe2_wells();
  IntelXe2Mmio mmio(dev.regs, false);
  const Xe2Identity id = identity_of(0xE20B, 2001, 1301);
  IntelXe2Forcewake fw(mmio, time, id, media_ip_engines(1301));
  CHECK(fw.reset() == ForcewakeStatus::Ok);
  dev.regs.clear_log();
  CHECK(fw.get_gt(Gt::Primary) == ForcewakeStatus::Ok);
  // The wake request: 0x00010001 to the GT request register.
  const auto requests = dev.regs.writes_to(0xA188);
  CHECK(!requests.empty() && requests.back() == 0x00010001u);
  CHECK((dev.regs.peek(0xDFC) & 1) == 1);
  fw.put_gt(Gt::Primary);
  // After the hold, the release is 0x00010000.
  time.advance(2'000);
  fw.gt(Gt::Primary).release_idle();
  CHECK(dev.regs.writes_to(0xA188).back() == 0x00010000u);
  CHECK((dev.regs.peek(0xDFC) & 1) == 0);

  // An engine's well on the media GT.
  dev.regs.clear_log();
  CHECK(fw.get_engine(EngineId::Vcs3) == ForcewakeStatus::Ok);
  CHECK(dev.regs.writes_to(0x380000 + 0xA540 + 12).back() == 0x00010001u);
  CHECK(fw.gt(Gt::Media).users(Domain::Vdbox3) == 1);
  fw.put_engine(EngineId::Vcs3);
  CHECK(fw.gt(Gt::Media).users(Domain::Vdbox3) == 0);

  // All wells of the media GT.
  CHECK(fw.get_all(Gt::Media) == ForcewakeStatus::Ok);
  CHECK(fw.gt(Gt::Media).users(Domain::Gsc) == 1 && fw.gt(Gt::Media).users(Domain::Vebox3) == 1);
  fw.put_all(Gt::Media);
  CHECK(fw.gt(Gt::Media).users(Domain::Gsc) == 0);
}

void test_forcewake_timeout_and_dead() {
  {
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    dev.add_xe2_wells(FakeIntelXe2Device::Mode::Never);
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Forcewake fw(mmio, time, identity_of(0xB080, 3000, 3000), media_ip_engines(3000));
    CHECK(fw.get_gt(Gt::Primary) == ForcewakeStatus::Timeout);
    CHECK(time.total_delay_us() >= 50'000);
    CHECK(fw.gt(Gt::Primary).users(Domain::Gt) == 0);
  }
  {
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    dev.add_xe2_wells();
    IntelXe2Mmio mmio(dev.regs, false);
    IntelXe2Forcewake fw(mmio, time, identity_of(0xB080, 3000, 3000), media_ip_engines(3000));
    dev.regs.set_dead(true);
    CHECK(fw.reset() == ForcewakeStatus::Dead);
    CHECK(fw.get_gt(Gt::Media) == ForcewakeStatus::Dead);
    CHECK(time.total_delay_us() < 50'000);
  }
  {
    // A slow well: acknowledged after a few reads.
    FakeIntelXe2Device dev;
    FakeDriverTime time;
    dev.add_well(0xA278, 0xD84, FakeIntelXe2Device::Mode::Delayed, 3);
    IntelXe2Mmio mmio(dev.regs, true);   // through the workaround wrapper too
    IntelXe2Forcewake fw(mmio, time, identity_of(0x64A0, 2004, 2000), media_ip_engines(2000));
    CHECK(fw.get_engine(EngineId::Rcs0) == ForcewakeStatus::Ok);
    CHECK(dev.regs.writes_to(kDummyRegister).size() >= 4 * 4);
  }
}

void test_threads() {
  FakeIntelXe2Device dev;
  FakeDriverTime time;
  dev.add_xe2_wells();
  dev.regs.poke(0x1234, 0x55);
  IntelXe2Mmio mmio(dev.regs, true);
  IntelXe2Forcewake fw(mmio, time, identity_of(0x64A0, 2004, 2000), media_ip_engines(2000));
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        const EngineId e = t % 2 ? EngineId::Vcs1 : EngineId::Ccs0;
        CHECK(fw.get_engine(e) == ForcewakeStatus::Ok);
        CHECK(mmio.read32(0x1234) == 0x55);
        fw.put_engine(e);
        if (t == 3 && i == 100) mmio.set_dummy_writes(false);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(fw.gt(Gt::Primary).users(Domain::Render) == 0 && fw.gt(Gt::Media).users(Domain::Vdbox1) == 0);
}

}  // namespace

int main() {
  test_workaround_predicate();
  test_dummy_writes_before_every_read();
  test_gt_offset();
  test_read64();
  test_poll_backoff();
  test_forcewake_registers();
  test_forcewake_wake_release();
  test_forcewake_timeout_and_dead();
  test_threads();
  if (g_failed) {
    printf("IntelXe2MmioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2MmioTest: all passed\n");
  return 0;
}
