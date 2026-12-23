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

// Host test of register access through a ring and the KIQ of Navi 1x (Navi1x.md 6.6, 10.4, 10.5, 10.6) against the unit's register model
// and an independent command-processor model (tests/FakeAmdNavi1xCp.hpp): every packet word worked out by hand from the document (the
// register-write control word per ring kind, COPY_DATA, the combined and the split write-then-wait for each microcode version that is one
// short of the limit, the KIQ fence with and without the generic-2 interrupt, SET_RESOURCES, MAP_QUEUES, UNMAP_QUEUES, QUERY_STATUS,
// INVALIDATE_TLBS), the register effects, a dead CP (fence time-outs with and without sleeping, the read slot kept after a time-out), a ring
// that is not ready, a full ring, argument errors, the ring test passing and failing, and four threads using the KIQ at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;
namespace g = reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kWbGpu = 0x0000004580000000ull;
constexpr uint64_t kRingGpu = 0x90000000ull;
constexpr uint32_t kRingWords = 1024;
constexpr CpFirmware kNew{0x46, 27, 0x68, 27, 0x5B, 27};
constexpr CpFirmware kOld{0x45, 27, 0x68, 27, 0x5B, 27};
using Words = std::vector<uint32_t>;

struct Rig {
  explicit Rig(ac::RingType type = ac::RingType::kKiq)
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", 0x1000),
        ring_memory(kRingWords, 0),
        ring(config(type), ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, wb, d.mmio, &doorbells),
        cp(ring_memory.data(), kRingWords, d.bar, [this](uint64_t address) -> uint32_t* {
          if (address < kWbGpu || address >= kWbGpu + 4ull * wb_memory.size() || (address & 3) != 0) return nullptr;
          return &wb_memory[(address - kWbGpu) / 4];
        }) {
    ok = ring.init() == ac::RingError::kNone;
    fences = std::make_unique<ac::AmdCoreFences>(wb, ring.fence_slot(), ac::ring_defaults(type).hw_submissions, d.time);
    cp.set_read_pointer_slot(&wb_memory[ring.rptr_slot()]);
    doorbells.define(0).on_write([this](uint64_t value) { cp.doorbell(value); });
  }
  static ac::RingConfig config(ac::RingType type) {
    ac::RingConfig c;
    c.type = type;
    c.use_doorbell = true;
    c.doorbell_slot = 0;
    return c;
  }
  uint64_t fence_address() const { return ring.slot_address(ring.fence_slot()); }

  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> ring_memory;
  ac::AmdCoreRing ring;
  std::unique_ptr<ac::AmdCoreFences> fences;
  FakeAmdNavi1xCp cp;
  bool ok = false;
};

constexpr uint32_t header(uint8_t opcode, uint32_t payload) { return 0xC0000000u | (payload - 1) << 16 | uint32_t{opcode} << 8; }
constexpr uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// The KIQ fence of 10.5: WRITE_DATA (DST_SEL 5, WR_CONFIRM) of the sequence to the fence slot.
Words fence_words(const Rig& r, uint32_t sequence) {
  return {header(0x37, 4), 5u << 8 | 1u << 20, lo(r.fence_address()), hi(r.fence_address()), sequence};
}

void test_write_and_read() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
  constexpr uint32_t kReg = 0x2D00;   // any register dword index
  CHECK(kiq.write_register(kReg, 0x12345678u) == KiqStatus::kOk);
  CHECK(r.cp.packets.size() == 2);
  // KIQ register write: WR_ONE_ADDR (bit 16) only.
  CHECK(r.cp.packets[0].words == Words({header(0x37, 4), 1u << 16, kReg, 0, 0x12345678u}));
  CHECK(r.cp.packets[1].words == fence_words(r, 1));
  CHECK(r.d.bar.peek(4ull * kReg) == 0x12345678u);
  // Read: COPY_DATA register (0) to memory (5 << 8) with confirm (1 << 20), into a write-back slot.
  r.d.bar.poke(4ull * 0x2D04, 0xA5A5F00Du);
  uint32_t value = 0;
  const uint32_t used = r.wb.used();
  CHECK(kiq.read_register(0x2D04, &value) == KiqStatus::kOk && value == 0xA5A5F00Du);
  CHECK(r.wb.used() == used);   // the slot was given back
  const FakeAmdNavi1xCp::Packet copy = r.cp.of(FakeAmdNavi1xCp::kCopyData).at(0);
  CHECK(copy.words.size() == 6 && copy.words[0] == header(0x40, 5) && copy.words[1] == 0x00100500u && copy.words[2] == 0x2D04 &&
        copy.words[3] == 0 && hi(kWbGpu) == copy.words[5]);
  CHECK(r.cp.packets.back().words == fence_words(r, 2));
  CHECK(r.cp.bad_memory == 0 && r.cp.bad_packets == 0);
}

void test_write_then_wait() {
  constexpr uint32_t kReq = 0x1A40, kAck = 0x1A50;
  // The new microcode: one WAIT_REG_MEM, FUNCTION 3 (equal), MEM_SPACE 0, OPERATION 1 (write then wait), ENGINE 0 (ME), interval 0x20.
  {
    Rig r;
    CHECK(r.ok);
    r.d.bar.define(4ull * kReq).on_write([&r](uint64_t v) { r.d.bar.poke(4ull * kAck, v); });   // the hub acknowledges
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
    CHECK(kiq.write_then_wait(kReq, kAck, 1u << 3, 1u << 3) == KiqStatus::kOk);
    CHECK(r.cp.packets.at(0).words == Words({header(0x3C, 6), 0x43u, kReq, kAck, 8, 8, 0x20}));
    CHECK(r.d.bar.writes_to(4ull * kReq) == std::vector<uint64_t>({8}));
  }
  // Each version one short of 6.6's limit (or a feature version of 26) splits the pair: WRITE_DATA, then WAIT_REG_MEM OPERATION 0.
  const CpFirmware short_of[] = {{0x45, 27, 0x68, 27, 0x5B, 27}, {0x46, 26, 0x68, 27, 0x5B, 27}, {0x46, 27, 0x67, 27, 0x5B, 27},
                                 {0x46, 27, 0x68, 26, 0x5B, 27}, {0x46, 27, 0x68, 27, 0x5A, 27}, {0x46, 27, 0x68, 27, 0x5B, 26}};
  for (const CpFirmware& fw : short_of) {
    CHECK(!write_wait_combined(fw) && write_then_wait_words(fw) == 12);
    Rig r;
    CHECK(r.ok);
    r.d.bar.define(4ull * kReq).on_write([&r](uint64_t v) { r.d.bar.poke(4ull * kAck, v); });
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, fw);
    CHECK(kiq.write_then_wait(kReq, kAck, 4, 4) == KiqStatus::kOk);
    CHECK(r.cp.packets.size() == 3);
    CHECK(r.cp.packets.at(0).words == Words({header(0x37, 4), 1u << 16, kReq, 0, 4}));
    CHECK(r.cp.packets.at(1).words == Words({header(0x3C, 6), 0x03u, kAck, 0, 4, 4, 0x20}));
  }
  CHECK(write_wait_combined(kNew) && write_then_wait_words(kNew) == 7);
  // A wait that is never satisfied stalls the CP: the fence times out.
  Rig r;
  CHECK(r.ok);
  AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
  CHECK(kiq.write_then_wait(kReq, kAck, 2, 2, false) == KiqStatus::kTimeout);
  CHECK(r.cp.stalled);
}

void test_emitters() {
  std::vector<uint32_t> buffer(64, 0);
  ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::CpGeneration::kGfx10);
  emit_register_write(w, RingKind::kGfx, 0x100, 1);       // ENGINE_SEL 1 (PFP) | WR_CONFIRM
  emit_register_write(w, RingKind::kCompute, 0x101, 2);   // WR_CONFIRM
  emit_register_write(w, RingKind::kKiq, 0x102, 3);       // WR_ONE_ADDR
  emit_write_then_wait(w, RingKind::kGfx, kNew, 0x200, 0x201, 1, 1);   // ENGINE 1 (PFP)
  emit_write_then_wait(w, RingKind::kCompute, kOld, 0x300, 0x301, 2, 2);
  CHECK(w.ok() && w.written() == 15 + 7 + 12);
  const Words expected = {header(0x37, 4), 0x40100000u, 0x100, 0, 1, header(0x37, 4), 0x00100000u, 0x101, 0, 2,
                          header(0x37, 4), 0x00010000u, 0x102, 0, 3, header(0x3C, 6), 0x143u, 0x200, 0x201, 1, 1, 0x20,
                          header(0x37, 4), 0x00100000u, 0x300, 0, 2, header(0x3C, 6), 0x03u, 0x301, 0, 2, 2, 0x20};
  CHECK(Words(buffer.begin(), buffer.begin() + 34) == expected);
  // A register index beyond 18 bits makes the writer fail.
  ac::AmdCorePm4Writer bad(ArrayView<uint32_t>(buffer.data(), buffer.size()), ac::CpGeneration::kGfx10);
  emit_register_write(bad, RingKind::kKiq, 1u << 18, 0);
  CHECK(!bad.ok());
}

void test_interrupt_fence() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew, true);
  CHECK(kiq.write_register(0x2D00, 7) == KiqStatus::kOk);
  CHECK(r.cp.packets.size() == 3);
  CHECK(r.cp.packets[1].words == fence_words(r, 1));
  // CPC_INT_STATUS (segment 0 word 0x1E55 = dword 0x30B5) = 0x20000000 raises source 178.
  CHECK(r.cp.packets[2].words == Words({header(0x37, 4), 1u << 16, 0x30B5u, 0, 0x20000000u}));
  CHECK(r.d.bar.peek(0x0C2D4) == 0x20000000u);
}

void test_kiq_packets() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
  // SET_RESOURCES (10.5): VMID_MASK 0 | QUEUE_TYPE 0; queue mask low, high; cleaner shader address >> 8 low, high; OAC mask 0; GDS 0.
  CHECK(kiq.set_resources(0x0000000F000000FFull, 0x0000001234567800ull) == KiqStatus::kOk);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kSetResources).at(0).words == Words({header(0xA0, 7), 0, 0x000000FFu, 0x0000000Fu, 0x12345678u, 0, 0, 0}));
  // MAP_QUEUES of compute queue 2 of pipe 3 of ME 1 (encoded 0), doorbell slot 6 (64-bit doorbell 3, compute ring 0).
  ac::MapQueue map;
  map.queue = 2;
  map.pipe = 3;
  map.me = 1;
  map.engine = ac::KiqEngine::kCompute;
  map.doorbell_slot = 6;
  map.mqd_address = 0x0000000123456000ull;
  map.wptr_address = 0x0000004580000100ull;
  CHECK(kiq.map_queue(map) == KiqStatus::kOk);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kMapQueues).at(0).words ==
        Words({header(0xA2, 6), 2u << 13 | 3u << 16 | 0u << 18 | 1u << 29, 6u << 2, 0x23456000u, 0x1u, 0x80000100u, 0x45u}));
  // A graphics queue: ME 0, ENGINE_SEL 4.
  ac::MapQueue gfx;
  gfx.me = 0;
  gfx.engine = ac::KiqEngine::kGfx;
  gfx.doorbell_slot = 0x116;
  CHECK(kiq.map_queue(gfx) == KiqStatus::kOk);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kMapQueues).at(1).words.at(1) == (4u << 26 | 1u << 29));
  // ME 2 is encoded 1; ME 0 on compute, ME 1 on graphics, the MES engine and an unaligned cleaner shader are refused before the ring.
  map.me = 2;
  CHECK(kiq.map_queue(map) == KiqStatus::kOk && r.cp.of(FakeAmdNavi1xCp::kMapQueues).at(2).words.at(1) == (2u << 13 | 3u << 16 | 1u << 18 | 1u << 29));
  const size_t before = r.cp.packets.size();
  map.me = 0;
  CHECK(kiq.map_queue(map) == KiqStatus::kBadRequest);
  gfx.me = 1;
  CHECK(kiq.map_queue(gfx) == KiqStatus::kBadRequest);
  gfx.me = 0;
  gfx.engine = ac::KiqEngine::kMes;
  CHECK(kiq.map_queue(gfx) == KiqStatus::kBadRequest);
  CHECK(kiq.set_resources(1, 0x80) == KiqStatus::kBadRequest);
  CHECK(r.cp.packets.size() == before);
  // UNMAP_QUEUES action 3 (preempt without unmapping) with its trailing fence, then action 0 with zeros.
  ac::UnmapQueue unmap;
  unmap.action = ac::UnmapAction::kPreemptNoUnmap;
  unmap.engine = ac::KiqEngine::kGfx;
  unmap.doorbell_slot = 0x116;
  unmap.fence_address = 0x0000004580000200ull;
  unmap.fence_value = 0x55;
  CHECK(kiq.unmap_queue(unmap) == KiqStatus::kOk);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kUnmapQueues).at(0).words ==
        Words({header(0xA3, 5), 3u | 4u << 26 | 1u << 29, 0x116u << 2, 0x80000200u, 0x45u, 0x55u}));
  unmap.action = ac::UnmapAction::kPreempt;
  unmap.engine = ac::KiqEngine::kCompute;
  CHECK(kiq.unmap_queue(unmap) == KiqStatus::kOk);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kUnmapQueues).at(1).words == Words({header(0xA3, 5), 1u << 29, 0x116u << 2, 0, 0, 0}));
  // QUERY_STATUS: COMMAND 2 << 30; doorbell << 2 | ENG_SEL << 25; address; value (written when idle).
  const uint64_t slot = kWbGpu + 4 * 0x200;
  CHECK(kiq.query_status(6, ac::KiqEngine::kCompute, slot, 0x1122334455667788ull) == KiqStatus::kOk);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kQueryStatus).at(0).words ==
        Words({header(0xA4, 6), 2u << 30, 6u << 2, lo(slot), hi(slot), 0x55667788u, 0x11223344u}));
  CHECK(r.wb_memory[0x200] == 0x55667788u && r.wb_memory[0x201] == 0x11223344u);
  // INVALIDATE_TLBS: DST_SEL 1, ALL_HUB bit 4, PASID << 5, FLUSH_TYPE << 29.
  CHECK(kiq.invalidate_tlbs(0x1234, 2, true) == KiqStatus::kOk);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kInvalidateTlbs).at(0).words == Words({header(0x98, 1), 1u | 1u << 4 | 0x1234u << 5 | 2u << 29}));
  CHECK(r.cp.bad_memory == 0);
}

void test_failures() {
  {
    Rig r;
    CHECK(r.ok);
    r.cp.hang = true;
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
    CHECK(kiq.write_register(0x2D00, 1, false) == KiqStatus::kTimeout);
    CHECK(r.d.time.total_delay_us() >= ac::AmdCoreKiq::kPollUs && r.d.time.total_delay_us() < ac::AmdCoreKiq::kPollUs + 1000);
    const uint64_t before = r.d.time.total_delay_us();
    uint32_t value = 0;
    const uint32_t used = r.wb.used();
    CHECK(kiq.read_register(0x2D04, &value) == KiqStatus::kTimeout);
    // Sleeping allowed: 5 ms polled, then 1000 sleeps of 5 ms.
    CHECK(r.d.time.total_delay_us() - before >= ac::AmdCoreKiq::kPollUs + ac::AmdCoreKiq::kRetries * ac::AmdCoreKiq::kSleepUs);
    CHECK(r.wb.used() == used + 1);   // the slot of a request that timed out stays taken
  }
  {
    Rig r;
    CHECK(r.ok);
    r.ring.set_ready(false);
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
    CHECK(kiq.write_register(0x2D00, 1) == KiqStatus::kNotReady && r.cp.packets.empty());
  }
  {
    Rig r;
    CHECK(r.ok);
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
    CHECK(kiq.write_register(1u << 18, 1) == KiqStatus::kBadRequest && r.cp.packets.empty());
    CHECK(kiq.write_register(0x2D00, 1) == KiqStatus::kOk);   // the reservation was dropped: the ring still works
    // A CP that stops consuming fills the ring: the next request finds no room.
    r.cp.hang = true;
    int no_room = 0;
    for (int i = 0; i < 8; ++i) no_room += kiq.write_register(0x2D00, 2, false) == KiqStatus::kNoRoom;
    CHECK(no_room > 0);
  }
  {
    Rig r;
    CHECK(r.ok);
    hardware::amd_core::AmdCoreWriteback& wb = r.wb;
    while (wb.allocate()) {
    }
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
    uint32_t value = 0;
    CHECK(kiq.read_register(0x2D04, &value) == KiqStatus::kNoWriteback && r.cp.packets.empty());
  }
}

void test_ring_test() {
  Rig r(ac::RingType::kCompute);
  CHECK(r.ok);
  CHECK(ring_test(r.ring, r.d.gc) == ac::RingTestResult::kPassed);
  // SCRATCH_REG0 (dword 0xC040) preset by MMIO, then SET_UCONFIG_REG offset 0x40, 0xDEADBEEF.
  CHECK(r.d.bar.writes_to(g::kScratchReg0).at(0) == 0xCAFEDEADu);
  CHECK(r.cp.packets.at(0).words == Words({header(0x79, 2), 0x40, 0xDEADBEEFu}));
  CHECK(r.ring.ready());
  Rig dead(ac::RingType::kCompute);
  CHECK(dead.ok);
  dead.cp.hang = true;
  CHECK(ring_test(dead.ring, dead.d.gc) == ac::RingTestResult::kTimeout);
  CHECK(!dead.ring.ready() && dead.d.time.total_delay_us() >= 100'000 - 1);
}

void test_threads() {
  Rig r;
  CHECK(r.ok);
  AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
  std::vector<std::thread> threads;
  int failures[4] = {};
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&kiq, &failures, t] {
      for (uint32_t i = 0; i < 25; ++i) {
        uint32_t value = 0;
        failures[t] += kiq.write_register(0x2D00 + t, i) != KiqStatus::kOk;
        failures[t] += kiq.read_register(0x2D00 + t, &value) != KiqStatus::kOk || value != i;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures[0] + failures[1] + failures[2] + failures[3] == 0);
  CHECK(r.cp.of(FakeAmdNavi1xCp::kCopyData).size() == 100 && r.cp.bad_packets == 0);
}

}  // namespace

int main() {
  test_write_and_read();
  test_write_then_wait();
  test_emitters();
  test_interrupt_fence();
  test_kiq_packets();
  test_failures();
  test_ring_test();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi1xKiqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xKiqTest: all passed\n");
  return 0;
}
