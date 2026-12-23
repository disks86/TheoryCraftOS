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

// Execlist submission on Gen9 (docs/Hardware/Intel/Gen9Skylake.md 10.1 to 10.3) on the GT model: the descriptor encoding, the four
// ELSP writes in the documented order, and the interpretation of the six-entry context status buffer, with the hardware's side played
// by the test as 10.3 describes it (an entry written to status-page dwords 0x10 + 2n / 0x11 + 2n, then the write pointer in dword 0x1F,
// the first event after the start sequence landing in entry 0).
#include <stdio.h>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSubmission.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::ExeclistElement;
using hardware::intel_mem::ExeclistEvent;
using hardware::intel_mem::ExeclistEventKind;
using hardware::intel_mem::ForcewakeStatus;
using hardware::intel_mem::MemStatus;
using drivertest::FakeIntelSklGt;
using drivertest::skl_identity;

namespace {

void test_descriptor() {
  const IntelSklIdentity skl = skl_identity(0x1912, 0x9);
  uint64_t d = 0;
  Gen9DescriptorConfig c;
  c.image_ggtt = 0x00ABC000;
  c.software_id = 0x1FFFFF;
  CHECK(gen9_descriptor(skl, c, &d) == MemStatus::Ok);
  CHECK(static_cast<uint32_t>(d) == (0x00ABC000u | kDescriptorLow48Bit));
  CHECK((d >> 32) == 0x1FFFFFu);   // ID in 52:32; 54:53 and the group ID 63:55 zero
  c.software_id = 5;
  c.legacy_32bit = true;
  c.force_restore = true;
  CHECK(gen9_descriptor(skl, c, &d) == MemStatus::Ok);
  CHECK(static_cast<uint32_t>(d) == (0x00ABC000u | 0x1u | 0x4u | (1u << 3) | 0x100u) && (d >> 32) == 5);
  // Refusals.
  c = Gen9DescriptorConfig{};
  c.image_ggtt = 0x00ABC000;
  c.software_id = 1u << 21;
  CHECK(gen9_descriptor(skl, c, &d) == MemStatus::BadArgument);
  c.software_id = 0;
  c.image_ggtt = 0x00ABC800;
  CHECK(gen9_descriptor(skl, c, &d) == MemStatus::BadArgument);
  c.image_ggtt = 0x100000000ull;
  CHECK(gen9_descriptor(skl, c, &d) == MemStatus::BadArgument);
  c.image_ggtt = 0;
  CHECK(gen9_descriptor(skl, c, &d) == MemStatus::BadArgument);
  CHECK(gen9_descriptor(skl, c, nullptr) == MemStatus::BadArgument);
  // Every Gen9 platform is Gen9 for the descriptor.
  for (uint16_t id : {uint16_t{0x5912}, uint16_t{0x3E92}, uint16_t{0x5A84}, uint16_t{0x3185}, uint16_t{0x9BC5}}) {
    c.image_ggtt = 0x1000;
    CHECK(gen9_descriptor(skl_identity(id, 0x0), c, &d) == MemStatus::Ok && static_cast<uint32_t>(d) == 0x1119u);
  }
  CHECK(csb_read_pointer_write(3) == 0x07000300u && csb_read_pointer_write(5) == 0x07000500u);
}

// The hardware side of the status buffer.
struct Csb {
  std::vector<uint32_t>& page;
  uint32_t write = 5;   // after the start sequence (7.2 step 6)
  void event(uint32_t low, uint32_t context_id) {
    write = (write + 1) % kCsbEntries;
    page[kCsbFirstDword + 2 * write] = low;
    page[kCsbFirstDword + 2 * write + 1] = context_id;
    page[0x1F] = write;
  }
};

uint64_t descriptor(uint64_t image, uint32_t id) {
  uint64_t d = 0;
  Gen9DescriptorConfig c;
  c.image_ggtt = image;
  c.software_id = id;
  CHECK(gen9_descriptor(skl_identity(0x1912, 0x9), c, &d) == MemStatus::Ok);
  return d;
}

uint32_t drain(IntelSklEngine& e, ExeclistEvent* events, uint32_t capacity) {
  uint32_t n = 0;
  CHECK(e.execlists().process_csb(ArrayView<ExeclistEvent>(events, capacity), &n) == MemStatus::Ok);
  return n;
}

void test_submission() {
  const IntelSklIdentity skl = skl_identity(0x1912, 0x9);
  FakeIntelSklGt gt(skl);
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
  std::vector<uint32_t> page(1024, 0);
  IntelSklEngine e(gt.uncore(), skl, Engine::Bcs0, ArrayView<uint32_t>(page.data(), page.size()), 0x7000);
  CHECK(e.start() == MemStatus::Ok);
  const uint32_t elsp = e.info().base + kElspOffset;
  Csb hw{page};
  ExeclistEvent ev[16];

  // One context: ELSP gets element 1 (empty: two zeros) first, then element 0 high and low.
  const uint64_t a = descriptor(0x10000, 1), b = descriptor(0x20000, 2), c = descriptor(0x30000, 3);
  gt.bar0().clear_log();
  const ExeclistElement one[1] = {{a, 100}};
  CHECK(e.execlists().submit(ArrayView<const ExeclistElement>(one)) == MemStatus::Ok);
  CHECK(gt.bar0().writes_to(elsp) == (std::vector<uint64_t>{0, 0, a >> 32, a & 0xFFFFFFFFu}));
  hw.event(csb::kIdleToActive, 1);
  uint32_t n = drain(e, ev, 16);
  CHECK(n == 1 && ev[0].kind == ExeclistEventKind::Promoted && ev[0].tag == 100);
  hw.event(csb::kContextComplete | csb::kActiveToIdle, 1);
  n = drain(e, ev, 16);
  CHECK(n == 2 && ev[0].kind == ExeclistEventKind::SwitchedOut && ev[0].tag == 100 && ev[0].completed && ev[1].kind == ExeclistEventKind::Idle);

  // Two contexts: element 0 runs, an element switch, then the list ends.
  gt.bar0().clear_log();
  const ExeclistElement two[2] = {{b, 200}, {c, 300}};
  CHECK(e.execlists().submit(ArrayView<const ExeclistElement>(two)) == MemStatus::Ok);
  CHECK(gt.bar0().writes_to(elsp) == (std::vector<uint64_t>{c >> 32, c & 0xFFFFFFFFu, b >> 32, b & 0xFFFFFFFFu}));
  hw.event(csb::kIdleToActive, 2);
  hw.event(csb::kElementSwitch | csb::kContextComplete, 2);
  hw.event(csb::kContextComplete | csb::kActiveToIdle, 3);
  n = drain(e, ev, 16);   // the write pointer wrapped past entry 5 in between
  CHECK(n == 4);
  CHECK(ev[0].kind == ExeclistEventKind::Promoted && ev[0].tag == 200);
  CHECK(ev[1].kind == ExeclistEventKind::SwitchedOut && ev[1].tag == 200 && ev[1].completed);
  CHECK(ev[2].kind == ExeclistEventKind::SwitchedOut && ev[2].tag == 300 && ev[2].completed);
  CHECK(ev[3].kind == ExeclistEventKind::Idle);
  // Consumed entries are marked so a stale one is never read twice.
  for (uint32_t i = 0; i < kCsbEntries; ++i)
    if (page[kCsbFirstDword + 2 * i] != 0) CHECK(page[kCsbFirstDword + 2 * i] == 0xFFFFFFFFu);

  // The same context in both elements is refused before anything is written.
  gt.bar0().clear_log();
  const ExeclistElement same[2] = {{a, 1}, {a, 2}};
  CHECK(e.execlists().submit(ArrayView<const ExeclistElement>(same)) == MemStatus::BadArgument);
  CHECK(gt.bar0().writes_to(elsp).empty());

  // Preemption: A runs, B is written over it; the "preempted" event promotes B and A leaves without completing.
  CHECK(e.execlists().submit(ArrayView<const ExeclistElement>(one)) == MemStatus::Ok);
  hw.event(csb::kIdleToActive, 1);
  n = drain(e, ev, 16);
  CHECK(n == 1 && ev[0].kind == ExeclistEventKind::Promoted);
  const ExeclistElement over[1] = {{b, 200}};
  CHECK(e.execlists().preempt(ArrayView<const ExeclistElement>(over)) == MemStatus::Ok);
  CHECK(e.execlists().preempt_flag());
  hw.event(csb::kPreempted, 1);
  n = drain(e, ev, 16);
  CHECK(n == 2 && ev[0].kind == ExeclistEventKind::SwitchedOut && ev[0].tag == 100 && !ev[0].completed);
  CHECK(ev[1].kind == ExeclistEventKind::Promoted && ev[1].tag == 200 && !e.execlists().preempt_flag());

  // Lite restore: B again with a new tail; the hardware reports preempted + lite restore and B continues (no switch-out).
  const ExeclistElement again[1] = {{b, 201}};
  CHECK(e.execlists().submit(ArrayView<const ExeclistElement>(again)) == MemStatus::Ok);
  hw.event(csb::kPreempted | csb::kLiteRestore, 2);
  n = drain(e, ev, 16);
  CHECK(n == 1 && ev[0].kind == ExeclistEventKind::Promoted && ev[0].tag == 201);
  hw.event(csb::kContextComplete | csb::kActiveToIdle, 2);
  n = drain(e, ev, 16);
  CHECK(n == 2 && ev[0].kind == ExeclistEventKind::SwitchedOut && ev[0].tag == 201 && ev[0].completed && ev[1].kind == ExeclistEventKind::Idle);
  CHECK(e.execlists().unexpected_waits() == 0 && e.execlists().torn_reads() == 0);

  // A write pointer outside the six entries is refused.
  page[0x1F] = 6;
  uint32_t count = 0;
  CHECK(e.execlists().process_csb(ArrayView<ExeclistEvent>(ev, 16), &count) == MemStatus::Invalid && count == 0);
  CHECK(gt.bar0().violations().empty());
}

}  // namespace

int main() {
  test_descriptor();
  test_submission();
  if (g_failed) {
    printf("IntelSklSubmissionTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelSklSubmissionTest: all passed\n");
  return 0;
}
