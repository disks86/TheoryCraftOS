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

// The access patterns of docs/Hardware/Intel/Gen9Skylake.md section 6 on a Gen9 GT model, through the memory-and-submission unit as
// the device instance uses it: the forcewake range table and the shadowed registers of 6.1 (typed here from the document's table, not
// taken from either unit's tables), the wake, release and reset sequences, steered reads of one instance (6.3), the two pcode commands
// (6.4) and the ring frequency table (15.3), the fault registers (5.2), and the timestamp clock (15.5).
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeIntelSklGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklDiagnostics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklFrequency.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::Domain;
using hardware::intel_mem::DomainMask;
using hardware::intel_mem::domain_bit;
using hardware::intel_mem::ForcewakeStatus;
using hardware::intel_mem::IntelMemPcode;
using hardware::intel_mem::MemStatus;
using hardware::intel_mem::PcodeStatus;
using drivertest::FakeIntelSklGt;
using drivertest::skl_identity;

namespace {

constexpr DomainMask R = domain_bit(Domain::Render), G = domain_bit(Domain::Gt), M = domain_bit(Domain::Media);

// Section 6.1, "Which domain a register needs", as printed.
struct Row {
  uint32_t first, last;
  DomainMask domains;
};
constexpr Row kDocumentTable[] = {
    {0x0000, 0x0AFF, G},     {0x0B00, 0x1FFF, 0},     {0x2000, 0x26FF, R},     {0x2700, 0x2FFF, G},     {0x3000, 0x3FFF, R},
    {0x4000, 0x51FF, G},     {0x5200, 0x7FFF, R},     {0x8000, 0x812F, G},     {0x8130, 0x813F, M},     {0x8140, 0x815F, R},
    {0x8160, 0x82FF, G},     {0x8300, 0x84FF, R},     {0x8500, 0x87FF, G},     {0x8800, 0x89FF, M},     {0x8A00, 0x8BFF, G},
    {0x8C00, 0x8CFF, R},     {0x8D00, 0x93FF, G},     {0x9400, 0x97FF, R | M}, {0x9800, 0xAFFF, G},     {0xB000, 0xB47F, R},
    {0xB480, 0xCFFF, G},     {0xD000, 0xD7FF, M},     {0xD800, 0xDFFF, G},     {0xE000, 0xE8FF, R},     {0xE900, 0x11FFF, G},
    {0x12000, 0x13FFF, M},   {0x14000, 0x19FFF, G},   {0x1A000, 0x1E9FF, M},   {0x1EA00, 0x243FF, G},   {0x24400, 0x247FF, R},
    {0x24800, 0x2FFFF, G},   {0x30000, 0x3FFFF, M},
};

void test_forcewake_table() {
  for (uint16_t device : {uint16_t{0x1912}, uint16_t{0x5A84}, uint16_t{0x3E92}}) {
    FakeIntelSklGt gt(skl_identity(device, 0));
    uint32_t expected_next = 0;
    for (const Row& row : kDocumentTable) {
      CHECK(row.first == expected_next);   // the table covers 0 to 0x3FFFF without a hole
      expected_next = row.last + 1;
      for (uint32_t at : {row.first, row.first + ((row.last - row.first) / 2 & ~3u), row.last & ~3u}) {
        if (gt.uncore().read_domains(at) != row.domains) printf("  read domains of %#x\n", at);
        CHECK(gt.uncore().read_domains(at) == row.domains);
      }
    }
    CHECK(expected_next == 0x40000);
    // 0x40000 and above: none (display, PCU), and the request/acknowledge registers themselves.
    for (uint32_t at : {0x40000u, 0x44200u, 0x101008u, 0x130044u, 0x138124u, 0x145998u}) CHECK(gt.uncore().read_domains(at) == 0);
    for (uint32_t at : {0x0D84u, 0x0D88u}) CHECK(gt.uncore().read_domains(at) == 0);
    // Shadowed: written without forcewake, read with it.
    for (uint32_t at : {0x2030u, 0x12030u, 0x1A030u, 0x22030u, 0xA008u, 0xA00Cu}) {
      CHECK(gt.uncore().write_domains(at) == 0);
      CHECK(gt.uncore().read_domains(at) != 0);
    }
    CHECK(gt.uncore().write_domains(0x1C030) == M);   // VCS1's tail is not in the list
    CHECK(gt.uncore().write_domains(0xA004) == G);
    CHECK(gt.uncore().write_domains(0xA010) == G);
  }
}

void test_forcewake_sequences() {
  FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
  auto& bar = gt.bar0();
  // Driver start: every request register cleared with 0xFFFF0000.
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
  CHECK(bar.writes_to(FakeIntelSklGt::kRenderRequest) == std::vector<uint64_t>{0xFFFF0000u});
  CHECK(bar.writes_to(FakeIntelSklGt::kGtRequest) == std::vector<uint64_t>{0xFFFF0000u});
  CHECK(bar.writes_to(FakeIntelSklGt::kMediaRequest) == std::vector<uint64_t>{0xFFFF0000u});
  bar.clear_log();
  // A render register: wait for the acknowledge to be clear, request, wait for it set; then the access.
  uint32_t value = 0;
  CHECK(gt.uncore().read32(0x2000, &value));
  CHECK(bar.writes_to(FakeIntelSklGt::kRenderRequest) == std::vector<uint64_t>{0x00010001u});
  CHECK(bar.read_count(FakeIntelSklGt::kRenderAck) >= 2);
  CHECK(bar.writes_to(FakeIntelSklGt::kGtRequest).empty() && bar.writes_to(FakeIntelSklGt::kMediaRequest).empty());
  // Released after about a millisecond of no use: 0x00010000.
  gt.forcewake().release_idle();
  CHECK(bar.writes_to(FakeIntelSklGt::kRenderRequest).size() == 1);
  gt.time().advance(2'000);
  gt.forcewake().release_idle();
  CHECK(bar.writes_to(FakeIntelSklGt::kRenderRequest) == (std::vector<uint64_t>{0x00010001u, 0x00010000u}));
  bar.clear_log();
  // A shadowed write takes no well; the ring tail of VCS1 takes media.
  CHECK(gt.uncore().write32(0x2030, 0x40));
  CHECK(bar.writes_to(FakeIntelSklGt::kRenderRequest).empty());
  CHECK(gt.uncore().write32(0x1C030, 0x40));
  CHECK(bar.writes_to(FakeIntelSklGt::kMediaRequest) == std::vector<uint64_t>{0x00010001u});
  // 0x9400 - 0x97FF needs render and media.
  bar.clear_log();
  gt.time().advance(2'000);
  gt.forcewake().release_idle();
  bar.clear_log();
  CHECK(gt.uncore().read32(0x9430, &value));
  CHECK(bar.writes_to(FakeIntelSklGt::kRenderRequest) == std::vector<uint64_t>{0x00010001u});
  CHECK(bar.writes_to(FakeIntelSklGt::kMediaRequest) == std::vector<uint64_t>{0x00010001u});
}

void test_forcewake_timeout() {
  FakeIntelSklGt gt(skl_identity(0x1912, 0x6));
  CHECK(gt.forcewake().reset() == ForcewakeStatus::Ok);
  gt.refuse_wake(true);
  gt.bar0().clear_log();
  const uint64_t before = gt.time().total_delay_us();
  uint32_t value = 0;
  CHECK(!gt.uncore().read32(0x2000, &value));
  const std::vector<uint64_t> writes = gt.bar0().writes_to(FakeIntelSklGt::kRenderRequest);
  // Request, ten fallback passes (set and release the fallback bit), the request withdrawn.
  CHECK(!writes.empty() && writes.front() == 0x00010001u && writes.back() == 0x00010000u);
  uint32_t fallback_set = 0, fallback_clear = 0;
  for (uint64_t w : writes) fallback_set += w == 0x80008000u, fallback_clear += w == 0x80000000u;
  CHECK(fallback_set == 10 && fallback_clear == 10);
  // 50 ms for the first wait, then 50 ms per pass plus 10 * p microseconds.
  CHECK(gt.time().total_delay_us() - before >= 11 * 50'000 + 550);
  CHECK(gt.forcewake().users(Domain::Render) == 0);
}

void test_steering() {
  const IntelSklIdentity id = skl_identity(0x1926, 0x6);   // SKL GT3: two slices
  FakeIntelSklGt gt(id);
  const uint32_t fuse2 = (3u << 25) | (0x8u << 20);         // slices 0 and 1, subslice 3 fused off
  gt.set_fuses(fuse2, {0, 0, 0});
  IntelSklTopology topology;
  CHECK(read_topology(gt.uncore(), id, &topology) == MemStatus::Ok);
  CHECK(IntelSklSteering::dss_mask(topology) == 0x77u);
  constexpr uint32_t kRowInstdone = 0xE164;
  gt.steered(kRowInstdone, [](uint32_t slice, uint32_t subslice) { return 0xA000u + slice * 0x100u + subslice; });
  gt.bar0().poke(0xFDC, 0x00000123u);   // the selector as firmware left it (low bits not ours)
  IntelSklSteering steering(gt.uncore(), topology);
  CHECK(steering.present(1, 2) && !steering.present(0, 3) && !steering.present(2, 0));
  gt.bar0().clear_log();
  uint32_t value = 0;
  CHECK(steering.read_instance(kRowInstdone, 1, 2, &value) == MemStatus::Ok);
  CHECK(value == 0xA102u);
  // Selector changed, register read, selector restored.
  CHECK(gt.bar0().writes_to(0xFDC) == (std::vector<uint64_t>{0x00000123u | (1u << 26) | (2u << 24), 0x00000123u}));
  CHECK(gt.bar0().peek(0xFDC) == 0x123u);
  // Absent instance and a register that is not steered: refused without an access.
  gt.bar0().clear_log();
  CHECK(steering.read_instance(kRowInstdone, 0, 3, &value) == MemStatus::Invalid);
  CHECK(steering.read_instance(0x2000, 0, 0, &value) == MemStatus::BadArgument);
  CHECK(gt.bar0().writes_to(0xFDC).empty());
  // Every instance.
  uint32_t all[kMaxSlices][kMaxSubslices];
  CHECK(steering.read_all(kRowInstdone, all) == MemStatus::Ok);
  for (uint32_t s = 0; s < kMaxSlices; ++s)
    for (uint32_t ss = 0; ss < kMaxSubslices; ++ss) CHECK(all[s][ss] == (steering.present(s, ss) ? 0xA000u + s * 0x100u + ss : 0u));
  CHECK(gt.bar0().peek(0xFDC) == 0x123u);
  // A copy the hardware has powered down reads zero (the model's assumption 5); the driver reports what it read.
  gt.absent(1, 1);
  CHECK(steering.read_instance(kRowInstdone, 1, 1, &value) == MemStatus::Ok && value == 0);
  // A write reaches every copy: one plain write.
  gt.bar0().clear_log();
  CHECK(steering.write_all(0xE194, 0x00010001u) == MemStatus::Ok);
  CHECK(gt.bar0().writes_to(0xE194) == std::vector<uint64_t>{0x00010001u});
  CHECK(gt.bar0().writes_to(0xFDC).empty());
  // Steered ranges of 6.3.
  for (uint32_t at : {0x5500u, 0x55FCu, 0x7000u, 0x7FFCu, 0x9400u, 0x97FCu, 0xB000u, 0xB3FCu, 0xE000u, 0xE7FCu}) CHECK(steered_register(at));
  for (uint32_t at : {0x54FCu, 0x5600u, 0x6FFCu, 0x8000u, 0x93FCu, 0x9800u, 0xB400u, 0xDFFCu, 0xE800u}) CHECK(!steered_register(at));
  // Several threads reading different instances: each sees its own instance (the selector change is under the MCR lock).
  std::vector<std::thread> threads;
  int wrong = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      const uint32_t s = t & 1u, ss = t == 3 ? 2u : t >> 1;   // (1, 1) reads 0: powered down above
      for (int i = 0; i < 200; ++i) {
        uint32_t v = 0;
        if (steering.read_instance(kRowInstdone, s, ss, &v) != MemStatus::Ok || v != 0xA000u + s * 0x100u + ss) __atomic_add_fetch(&wrong, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (auto& th : threads) th.join();
  CHECK(wrong == 0);
  CHECK(gt.bar0().peek(0xFDC) == 0x123u);
  // A device that stopped answering.
  gt.bar0().set_dead(true);
  CHECK(steering.read_instance(kRowInstdone, 0, 0, &value) != MemStatus::Ok);
  CHECK(gt.bar0().violations().empty());
}

void test_pcode() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  FakeIntelSklGt gt(id);
  std::vector<uint32_t> commands, data;
  uint32_t fail_at = 0, fail_code = 0;
  gt.pcode([&](uint32_t mailbox, uint32_t data0, uint32_t data1) -> FakeIntelSklGt::PcodeReply {
    commands.push_back(mailbox);
    data.push_back(data0);
    CHECK(data1 == 0);
    if (fail_at && commands.size() == fail_at) return {fail_code, data0};
    if ((mailbox & 0xFFu) == 0x1A) return {0, 0x00000B00u};   // RPe = 11 x 50 MHz
    return {0, data0};
  });
  IntelMemPcode pcode(gt.bar0(), gt.time(), id.mem_device());
  // 0x1A: bits 15:8 times 3, clamped.
  uint32_t rpe = 0;
  CHECK(read_efficient_frequency(pcode, id, 6, 60, &rpe) == PcodeStatus::Ok && rpe == 33);
  CHECK(commands.size() == 1 && commands[0] == 0x8000001Au);
  CHECK(read_efficient_frequency(pcode, id, 40, 60, &rpe) == PcodeStatus::Ok && rpe == 40);
  CHECK(read_efficient_frequency(pcode, id, 6, 20, &rpe) == PcodeStatus::Ok && rpe == 20);
  CHECK(read_efficient_frequency(pcode, id, 30, 20, &rpe) == PcodeStatus::IllegalData);
  CHECK(frequency_mhz(33) == 550 && frequency_mhz(3) == 50);
  // The ring frequency table: from 550 MHz (33 units, 11 in 50 MHz units) down to 150 MHz (9 units, 3).
  commands.clear();
  data.clear();
  uint32_t written = 0;
  CHECK(write_ring_frequency_table(pcode, id, 9, 33, &written) == PcodeStatus::Ok && written == 9);
  CHECK(commands.size() == 9);
  for (uint32_t i = 0; i < commands.size() && i < 9; ++i) {
    const uint32_t gpu = 11 - i;
    CHECK(commands[i] == 0x80000008u);
    CHECK(data[i] == ((gpu << 16) | gpu));
  }
  CHECK(ring_frequency_entry(11, 0, 11) == 0x000B000Bu && ring_frequency_entry(3, 2, 4) == 0x00040203u);
  // A refused command stops the table there.
  commands.clear();
  fail_at = 3;
  fail_code = 1;
  CHECK(write_ring_frequency_table(pcode, id, 9, 33, &written) == PcodeStatus::IllegalCommand && written == 2);
  CHECK(commands.size() == 3);
  fail_at = 0;
  // A firmware that never answers: busy 250 us, then the default timeout.
  gt.pcode_hang(true);
  const uint64_t before = gt.time().total_delay_us();
  CHECK(write_ring_frequency_table(pcode, id, 9, 33, &written) == PcodeStatus::Timeout && written == 0);
  CHECK(gt.time().total_delay_us() - before >= IntelMemPcode::kWriteBusyPollUs + IntelMemPcode::kWriteDefaultTimeoutUs);
  // The mailbox is still busy from that command: the next request does not write anything.
  gt.bar0().clear_log();
  CHECK(read_efficient_frequency(pcode, id, 6, 60, &rpe) == PcodeStatus::Busy);
  CHECK(gt.bar0().writes().empty());
  gt.pcode_hang(false);
  // LP: neither command exists.
  const IntelSklIdentity bxt = skl_identity(0x5A84, 0x9);
  FakeIntelSklGt lp(bxt);
  IntelMemPcode lp_pcode(lp.bar0(), lp.time(), bxt.mem_device());
  CHECK(read_efficient_frequency(lp_pcode, bxt, 6, 60, &rpe) == PcodeStatus::Unsupported);
  CHECK(write_ring_frequency_table(lp_pcode, bxt, 9, 33, &written) == PcodeStatus::Unsupported);
  CHECK(lp.bar0().writes().empty());
}

void test_faults() {
  const IntelSklIdentity id = skl_identity(0x1912, 0x6);
  FakeIntelSklGt gt(id);
  const uint32_t fault = 1u | (2u << 1) | (0x55u << 3) | (1u << 11) | (5u << 12) | (0xABCu << 20);
  gt.bar0().poke(kRingFault, fault);
  gt.bar0().poke(kFaultTlbData0, 0x12345u);
  gt.bar0().poke(kFaultTlbData1, 0x13u);
  IntelSklFault f;
  CHECK(read_fault(gt.uncore(), &f) == MemStatus::Ok);
  CHECK(f.valid && f.type == FaultType::InvalidPdpe && f.source == 0x55 && f.engine_id == 5);
  CHECK(f.address == ((uint64_t{0x12345} << 12) | (uint64_t{3} << 44)));
  CHECK(f.ggtt);   // DATA1 bit 4, not RING_FAULT bit 11
  CHECK(!decode_fault(fault, 0, 0x3).ggtt);
  CHECK(decode_fault(0x6, 0, 0).type == FaultType::InvalidPml4e && !decode_fault(0x6, 0, 0).valid);
  CHECK(decode_fault(0, 0xFFFFFFFFu, 0xF).address == 0x0000FFFFFFFFF000ull);
  // Clear: read, write back without bit 0, posting read.
  gt.bar0().clear_log();
  CHECK(clear_fault(gt.uncore()) == MemStatus::Ok);
  CHECK(gt.bar0().writes_to(kRingFault) == std::vector<uint64_t>{fault & ~1u});
  CHECK(gt.bar0().read_count(kRingFault) == 2);
  const auto accesses = gt.bar0().accesses();
  CHECK(!accesses.empty() && accesses.back().offset == kRingFault && !accesses.back().write);
  // Nothing pending: nothing written.
  gt.bar0().clear_log();
  CHECK(clear_fault(gt.uncore()) == MemStatus::Ok);
  CHECK(gt.bar0().writes_to(kRingFault).empty());
  gt.bar0().set_dead(true);
  CHECK(read_fault(gt.uncore(), &f) != MemStatus::Ok && !f.valid);
  CHECK(clear_fault(gt.uncore()) != MemStatus::Ok);
  for (FaultType t : {FaultType::InvalidPte, FaultType::InvalidPde, FaultType::InvalidPdpe, FaultType::InvalidPml4e}) CHECK(fault_type_name(t)[0] != '?');
}

void test_timestamp_clock() {
  {
    const IntelSklIdentity id = skl_identity(0x1912, 0x6);
    FakeIntelSklGt gt(id);
    IntelSklTimestamp ts;
    gt.bar0().poke(0xA26C, 2u << 1);   // crystal, shift 2: 24 MHz >> 1
    CHECK(read_timestamp_clock(gt.uncore(), id, &ts) == MemStatus::Ok);
    CHECK(ts.clock.hz() == 12'000'000 && !ts.divide_logic && ts.as_expected);
    CHECK(ts.clock.ticks_to_ns(12) == 1000);
    CHECK(ts.clock.us_to_rps_units(16'000) == 12'000);   // 0.75 per microsecond (15.3)
    gt.bar0().poke(0xA26C, 3u << 1);   // shift 3: the crystal itself
    CHECK(read_timestamp_clock(gt.uncore(), id, &ts) == MemStatus::Ok);
    CHECK(ts.clock.hz() == 24'000'000 && !ts.as_expected);
    gt.bar0().poke(0xA26C, 0);         // shift 0: 24 MHz >> 3
    CHECK(read_timestamp_clock(gt.uncore(), id, &ts) == MemStatus::Ok && ts.clock.hz() == 3'000'000);
    gt.bar0().poke(0xA26C, 1);         // divide logic: (23 + 1) MHz + 1 MHz / (0 + 1)
    gt.bar0().poke(0x44074, 23);
    CHECK(read_timestamp_clock(gt.uncore(), id, &ts) == MemStatus::Ok && ts.divide_logic && ts.clock.hz() == 25'000'000);
    gt.bar0().poke(0xA26C, 0xFFFFFFFFu);
    CHECK(read_timestamp_clock(gt.uncore(), id, &ts) == MemStatus::Dead && !ts.clock.valid());
  }
  {
    const IntelSklIdentity id = skl_identity(0x3185, 0x0);   // Gemini Lake: 19.2 MHz crystal
    FakeIntelSklGt gt(id);
    IntelSklTimestamp ts;
    gt.bar0().poke(0xA26C, 3u << 1);
    CHECK(read_timestamp_clock(gt.uncore(), id, &ts) == MemStatus::Ok);
    CHECK(ts.clock.hz() == 19'200'000 && ts.as_expected);
    gt.bar0().poke(0xA26C, 1);         // divide logic giving 19.2 MHz: (18 + 1) MHz + 1 MHz / (4 + 1)
    gt.bar0().poke(0x44074, 18u | (4u << 12));
    CHECK(read_timestamp_clock(gt.uncore(), id, &ts) == MemStatus::Ok && ts.clock.hz() == 19'200'000 && ts.as_expected);
  }
}

}  // namespace

int main() {
  test_forcewake_table();
  test_forcewake_sequences();
  test_forcewake_timeout();
  test_steering();
  test_pcode();
  test_faults();
  test_timestamp_clock();
  if (g_failed == 0) printf("IntelSklGtAccessTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
