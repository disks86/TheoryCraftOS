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

// Section 6 of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md ("Forcewake", "GT write FIFO") for the three chips, as the unit uses it: the
// MemoryAndSubmission unit's forcewake and uncore over the unit's serialized BAR and the GT model with its forcewake switch. Exact request
// sequences, the Ivy Bridge ECOBUS probe in both outcomes, Bay Trail's two wells and their ranges, every timeout, a dead device, the FIFO
// wait, and checklist item 2 of section 18 (RING_TAIL reads back a written value only while forcewake is held; the thread status reads 0
// after a wake). Differences from section 6 are pinned (status file R4, R5).
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelGen7Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Serialized.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemForcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

using namespace hardware::intel_gen7;
namespace im = hardware::intel_mem;
using im::Domain;
using im::ForcewakeStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

struct Rig {
  explicit Rig(uint16_t device, bool mt = true, bool gate = false)
      : v(variant(device)), bar(gt.regs), fw(bar, time, {mem_device(v)}), uncore(bar, time, fw, mem_device(v)) {
    gt.follow_forcewake(mt, gate);
  }
  // The writes to one register since `from`.
  std::vector<uint64_t> writes(uint32_t offset, size_t from = 0) {
    const std::vector<uint64_t> all = gt.regs.writes_to(offset);
    return std::vector<uint64_t>(all.begin() + static_cast<long>(from < all.size() ? from : all.size()), all.end());
  }
  Gen7Variant v;
  drivertest::FakeDriverTime time;
  drivertest::FakeIntelGen7Gt gt;
  IntelGen7SerializedBar bar;
  im::IntelMemForcewake fw;
  im::IntelMemUncore uncore;
};

constexpr uint64_t kSet = 0x00010001, kClear = 0x00010000, kReset = 0xffff0000;

void test_haswell() {
  Rig r(0x0416);
  CHECK(r.fw.scheme() == im::ForcewakeScheme::Haswell);
  CHECK(r.fw.reset() == ForcewakeStatus::Ok);
  CHECK(r.writes(0xa188) == std::vector<uint64_t>{kReset});
  im::ForcewakeRegisters regs;
  CHECK(r.fw.registers_of(Domain::Render, &regs) && regs.request == 0xa188 && regs.ack == 0x130044);
  // Acquire: ack 0 first, the request, ack 1, then the GT thread status.
  const size_t before = r.gt.regs.accesses().size();
  CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Ok);
  std::vector<std::pair<uint64_t, bool>> seq;
  const auto accesses = r.gt.regs.accesses();
  for (size_t i = before; i < accesses.size(); ++i) seq.push_back({accesses[i].offset, accesses[i].write});
  const std::vector<std::pair<uint64_t, bool>> expected = {{0x130044, false}, {0xa188, true}, {0x130044, false}, {0x13805c, false}};
  CHECK(seq == expected);
  CHECK(r.writes(0xa188, 1) == std::vector<uint64_t>{kSet});
  CHECK(r.gt.awake());
  r.fw.put_now(im::domain_bit(Domain::Render));
  CHECK(r.writes(0xa188, 1) == (std::vector<uint64_t>{kSet, kClear}) && !r.gt.awake());
  // The one well covers 0x0-0x3ffff; nothing above.
  CHECK(r.uncore.read_domains(0x2030) == im::domain_bit(Domain::Render) && r.uncore.read_domains(0x3fffc) == im::domain_bit(Domain::Render));
  CHECK(r.uncore.read_domains(0x44000) == 0 && r.uncore.read_domains(0x138124) == 0 && r.uncore.read_domains(0x101008) == 0);
}

void test_ivybridge_mt() {
  Rig r(0x0162, true);
  CHECK(r.fw.reset() == ForcewakeStatus::Ok && !r.fw.ivb_fell_back());
  // The probe of section 6: the masked reset, FORCEWAKE = 0 posted by an ECOBUS read, a wake through the MT pair, ECOBUS, the release.
  CHECK(r.writes(0xa188) == (std::vector<uint64_t>{kReset, kSet, kClear}));
  CHECK(r.writes(0xa18c) == std::vector<uint64_t>{0});
  CHECK(r.gt.regs.wrote_in_order({{0xa188, kReset}, {0xa18c, 0}, {0xa188, kSet}, {0xa188, kClear}}));
  CHECK(r.gt.regs.read_count(0xa180) == 2);
  im::ForcewakeRegisters regs;
  CHECK(r.fw.registers_of(Domain::Render, &regs) && regs.request == 0xa188 && regs.ack == 0x130040);
  CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Ok && r.gt.awake());
  r.fw.put_now(im::domain_bit(Domain::Render));
  CHECK(!r.gt.awake());
}

void test_ivybridge_legacy() {
  Rig r(0x0162, false);
  CHECK(r.fw.reset() == ForcewakeStatus::Ok && r.fw.ivb_fell_back());
  im::ForcewakeRegisters regs;
  CHECK(r.fw.registers_of(Domain::Render, &regs) && regs.request == 0xa18c && regs.ack == 0x130090);
  const size_t before = r.gt.regs.writes_to(0xa18c).size();
  CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Ok && r.gt.awake());
  r.fw.put_now(im::domain_bit(Domain::Render));
  CHECK(!r.gt.awake());
  // R5: section 6 writes the legacy register 1 and 0 (not masked); the wave 1 code writes the masked forms 0x00010001 / 0x00010000,
  // whose bit 0 is the same.
  CHECK(r.writes(0xa18c, before) == (std::vector<uint64_t>{kSet, kClear}));
}

void test_baytrail() {
  Rig r(0x0f31);
  CHECK(r.fw.scheme() == im::ForcewakeScheme::Valleyview);
  CHECK(r.fw.reset() == ForcewakeStatus::Ok);
  CHECK(r.writes(0x1300b0) == std::vector<uint64_t>{kReset} && r.writes(0x1300b8) == std::vector<uint64_t>{kReset});
  im::ForcewakeRegisters regs;
  CHECK(r.fw.registers_of(Domain::Render, &regs) && regs.request == 0x1300b0 && regs.ack == 0x1300b4);
  CHECK(r.fw.registers_of(Domain::Media, &regs) && regs.request == 0x1300b8 && regs.ack == 0x1300bc);
  // The ranges of section 6.
  const im::DomainMask render = im::domain_bit(Domain::Render), media = im::domain_bit(Domain::Media);
  const struct { uint32_t offset; im::DomainMask domains; } ranges[] = {
      {0x2000, render}, {0x3ffc, render}, {0x5000, render}, {0x7ffc, render}, {0xb000, render}, {0x11ffc, render}, {0x2e000, render},
      {0x2fffc, render}, {0x12000, media}, {0x13ffc, media}, {0x22000, media}, {0x23ffc, media}, {0x30000, media}, {0x3fffc, media},
      {0x4000, 0}, {0x4ffc, 0}, {0x8000, 0}, {0x14000, 0}, {0x44000, 0}, {0x182100, 0},
  };
  for (const auto& range : ranges) CHECK(r.uncore.read_domains(range.offset) == range.domains);
  // A media register wakes only the media well, and no thread-status wait (Ivy Bridge and Haswell only).
  const size_t thread_reads = r.gt.regs.read_count(0x13805c);
  uint32_t value = 0;
  CHECK(r.uncore.read32(0x12030, &value));
  CHECK(r.writes(0x1300b8, 1) == std::vector<uint64_t>{kSet} && r.writes(0x1300b0, 1).empty());
  CHECK(r.gt.regs.read_count(0x13805c) == thread_reads);
}

void test_timeouts() {
  {
    // The acknowledge never comes: 50 ms, then the request is withdrawn.
    Rig r(0x0416);
    CHECK(r.fw.reset() == ForcewakeStatus::Ok);
    r.gt.regs.define(0x130044).on_read([](uint64_t) -> uint64_t { return 0; });
    const uint64_t t0 = r.time.total_delay_us();
    CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Timeout);
    CHECK(r.time.total_delay_us() - t0 >= im::IntelMemForcewake::kAckTimeoutUs);
    CHECK(r.writes(0xa188, 1) == (std::vector<uint64_t>{kSet, kClear}));
    CHECK(r.fw.users(Domain::Render) == 0 && r.fw.failed_wakes() == 1);
    // An access through the uncore then fails without touching the register.
    uint32_t value = 0x5a5a;
    CHECK(!r.uncore.read32(0x2030, &value) && value == 0x5a5a && r.gt.regs.read_count(0x2030) == 0);
  }
  {
    // A previous release that never clears: step 1's wait runs out; no fallback before gen 9, the request is still made.
    Rig r(0x0416);
    CHECK(r.fw.reset() == ForcewakeStatus::Ok);
    r.gt.regs.define(0x130044).on_read([](uint64_t) -> uint64_t { return 1; });
    CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Ok);
    CHECK(r.time.total_delay_us() >= im::IntelMemForcewake::kAckTimeoutUs && r.fw.fallback_wakes() == 0);
    r.fw.put_now(im::domain_bit(Domain::Render));
  }
  {
    // The GT thread never becomes ready: 5 ms.
    Rig r(0x0162);
    CHECK(r.fw.reset() == ForcewakeStatus::Ok);
    r.gt.regs.define(0x13805c).on_read([](uint64_t) -> uint64_t { return 7; });
    const uint64_t t0 = r.time.total_delay_us();
    CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Timeout);
    const uint64_t waited = r.time.total_delay_us() - t0;
    CHECK(waited >= im::IntelMemForcewake::kThreadStatusTimeoutUs && waited < im::IntelMemForcewake::kAckTimeoutUs);
    CHECK(!r.gt.awake());
  }
  {
    // A dead device.
    Rig r(0x0f31);
    r.gt.regs.set_dead(true);
    CHECK(r.fw.reset() == ForcewakeStatus::Dead);
  }
  {
    Rig r(0x0416);
    CHECK(r.fw.reset() == ForcewakeStatus::Ok);
    r.gt.regs.set_dead(true);
    CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Dead);
  }
}

void test_fifo() {
  for (const uint16_t device : {0x0162, 0x0f31, 0x0416}) {
    Rig r(device);
    CHECK(r.fw.reset() == ForcewakeStatus::Ok);
    // GTFIFODBG is cleared by writing its value back.
    r.gt.regs.define(0x120000).write_one_to_clear(0xFFFFFFFF);
    r.gt.regs.poke(0x120000, 0x5);
    CHECK(r.uncore.start() && r.gt.regs.peek(0x120000) == 0 && r.writes(0x120000) == std::vector<uint64_t>{0x5});
    // Room (more than 20 free): each write to a GT register reads GTFIFOCTL first (Bay Trail must; the others may).
    const size_t reads = r.gt.regs.read_count(0x120008);
    for (uint32_t i = 0; i < 4; ++i) CHECK(r.uncore.write32(0x2030 + 4 * (i & 1), i));
    CHECK(r.gt.regs.read_count(0x120008) - reads == 4);
    // A write outside the wells does not wait for the FIFO.
    CHECK(r.uncore.write32(0x44004, 1) && r.gt.regs.read_count(0x120008) - reads == 4);
    // 20 free is not enough: the wait runs 10 ms, the write is made anyway and the failure reported.
    r.gt.regs.define(0x120008).on_read([](uint64_t) -> uint64_t { return 20; });
    const uint64_t t0 = r.time.total_delay_us();
    CHECK(!r.uncore.write32(0x2030, 0x77));
    CHECK(r.time.total_delay_us() - t0 >= im::IntelMemUncore::kGtFifoTimeoutUs && r.uncore.fifo_timeouts() == 1);
    CHECK(r.writes(0x2030).back() == 0x77);
    // 21 free: no wait.
    r.gt.regs.define(0x120008).on_read([](uint64_t) -> uint64_t { return 21; });
    const uint64_t t1 = r.time.total_delay_us();
    CHECK(r.uncore.write32(0x2030, 0x78) && r.time.total_delay_us() == t1);
  }
}

// Section 18 item 2.
void test_ring_tail_needs_forcewake() {
  for (const uint16_t device : {0x0162, 0x0416, 0x0f31}) {
    Rig r(device, true, true);
    r.gt.gated(0x2030);   // RING_TAIL of the render engine
    CHECK(r.fw.reset() == ForcewakeStatus::Ok);
    r.fw.release_idle();
    // Without forcewake: the write is lost, the read garbage (0 in the model).
    r.uncore.raw_write32(0x2030, 0x1238);
    CHECK(r.uncore.raw_read32(0x2030) == 0);
    // Through the uncore (the well taken around each access) it reads back.
    uint32_t value = 0;
    CHECK(r.uncore.write32(0x2030, 0x1238) && r.uncore.read32(0x2030, &value) && value == 0x1238);
    // After the wake the GT thread status reads 0 (the model's), and the driver read it on Ivy Bridge and Haswell.
    CHECK((r.gt.regs.peek(0x13805c) & 7u) == 0);
    CHECK((r.gt.regs.read_count(0x13805c) > 0) == !r.v.byt());
    // Held: raw accesses work too.
    CHECK(r.fw.get(im::domain_bit(Domain::Render)) == ForcewakeStatus::Ok);
    r.uncore.raw_write32(0x2030, 0x2000);
    CHECK(r.uncore.raw_read32(0x2030) == 0x2000);
    r.fw.put_now(im::domain_bit(Domain::Render));
    r.time.advance(2 * im::IntelMemForcewake::kHoldUs);
    r.fw.release_idle();
    CHECK(!r.gt.awake() && r.uncore.raw_read32(0x2030) == 0);
  }
}

}  // namespace

int main() {
  test_haswell();
  test_ivybridge_mt();
  test_ivybridge_legacy();
  test_baytrail();
  test_timeouts();
  test_fifo();
  test_ring_tail_needs_forcewake();
  if (g_failed) {
    printf("IntelGen7ForcewakeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7ForcewakeTest: all passed\n");
  return 0;
}
