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

// Host test of the GFX8 SDMA engines (docs/Hardware/AMD/VolcanicIslandsPolaris.md 13.1, 13.2, 7.8 "SDMA 2.4", 14.2): the phase quantum,
// the ring programming of 13.2 step 2 register by register in the SDMA 3, SR-IOV and SDMA 2.4 forms, the whole start sequence with the
// ring tests against tests/FakeAmdPolarisSdma.hpp (doorbell, register and polled publishing), submission with padding, wrap-around, fences,
// a full ring and over-long submissions, the IB test with its failures, stop, soft reset, busy, the trap and illegal-write interrupts, the
// ring memory with allocation and GART failures, and several threads submitting to one ring.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisSdma.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisSdma.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisSdmaBar;
using fakepolaris::FakeAmdPolarisSdmaDoorbells;
using fakepolaris::FakeAmdPolarisSdmaEngine;
using fakepolaris::FakeAmdPolarisVram;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGartStart = 0xFFF0000000ull;
constexpr uint64_t kGartBytes = 256ull << 20;

// One chip's machine: the register model, the GART over a VRAM window, the SDMA model and its doorbells.
struct Machine {
  explicit Machine(Chip chip, bool register_bar = false)
      : gpu(chip_info(chip).apu),
        bar(gpu, engine),
        access(register_bar ? static_cast<hardware::driver::IRegisterSpace&>(bar) : gpu, time, chip_info(chip)),
        table(kGartBytes / 4096 * 8),
        gart(access, table, 0xF400000000ull, GartPlacement{kGartStart, kGartBytes}, 0x9000),
        engine(gpu, gart),
        doorbells(gpu, engine),
        sdma(access, &doorbells) {
    if (!gart.initialize()) printf("FAILED: GART initialize\n");
  }
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  FakeAmdPolarisSdmaBar bar;
  AmdPolarisAccess access;
  FakeAmdPolarisVram table;
  AmdPolarisGart gart;
  FakeAmdPolarisSdmaEngine engine;
  FakeAmdPolarisSdmaDoorbells doorbells;
  AmdPolarisSdma sdma;
  drivertest::DmaArena arena;
  AmdPolarisSdmaRingMemory memory[2];

  bool allocate(uint64_t ring_bytes = kSdmaRingBytes) {
    return memory[0].allocate(arena, gart, ring_bytes) == VmResult::Done && memory[1].allocate(arena, gart, ring_bytes) == VmResult::Done;
  }
  SdmaRingConfig configs[2];
  ArrayView<const SdmaRingConfig> rings() {
    configs[0] = memory[0].config();
    configs[1] = memory[1].config();
    return ArrayView<const SdmaRingConfig>(configs, 2);
  }
};

// Machine's members are constructed in declaration order; `bar` and `engine` refer to each other only by reference, so the order above is
// safe (FakeAmdPolarisSdmaBar keeps the reference, the engine is used only after construction).

void test_phase_quantum() {
  CHECK_EQ(sdma_phase_quantum(0), 0);
  CHECK_EQ(sdma_phase_quantum(32), 32u << 8);
  CHECK_EQ(sdma_phase_quantum(0xFFFF), 0xFFFFu << 8);
  CHECK_EQ(sdma_phase_quantum(0x10000), (0x8000u << 8) | 1);
  CHECK_EQ(sdma_phase_quantum(0x1FFFF), (0x8000u << 8) | 2);   // 0x10000 still too large: halved again
  CHECK_EQ(sdma_phase_quantum(0x20001), (0x8001u << 8) | 2);   // rounding up
  CHECK_EQ(sdma_phase_quantum(0xFFFFFFFF), (0xFFFFu << 8) | 15);   // UNIT would be 17: clamped
  CHECK_EQ(sdma_soft_reset_bit(0), 1u << 20);
  CHECK_EQ(sdma_soft_reset_bit(1), 1u << 6);
  CHECK_EQ(sdma_busy_bit(0), 1u << 5);
  CHECK_EQ(sdma_busy_bit(1), 1u << 6);
  CHECK_EQ(sdma_register(1, reg::kSdma0GfxRbCntl), 0x3680);
  CHECK_EQ(sdma_doorbell(0), 0x1E0);
  CHECK_EQ(sdma_doorbell(1), 0x1E1);
  CHECK(sdma_publish_mode(chip_info(Chip::Polaris10), false) == SdmaPublish::Doorbell);
  CHECK(sdma_publish_mode(chip_info(Chip::Tonga), true) == SdmaPublish::Polled);
  CHECK(sdma_publish_mode(chip_info(Chip::Topaz), false) == SdmaPublish::Register);
  CHECK(sdma_publish_mode(chip_info(Chip::Topaz), true) == SdmaPublish::Register);
  CHECK(strcmp(sdma_status_name(SdmaStatus::RingFull), "ring full") == 0);
}

// The register writes of 13.2 step 2 for one engine, in order.
std::vector<FakeAmdPolarisGpu::Write> expected_program(uint32_t engine, const SdmaRingConfig& c, uint32_t rb_size, SdmaPublish publish,
                                                       uint32_t gb_addr_config) {
  const uint32_t b = engine * 0x200;
  std::vector<FakeAmdPolarisGpu::Write> w;
  for (uint32_t vmid = 0; vmid < 16; ++vmid) {
    w.push_back({reg::kSrbmGfxCntl, vmid << 4});
    w.push_back({reg::kSdma0GfxVirtualAddr + b, 0});
    w.push_back({reg::kSdma0GfxApe1Cntl + b, 0});
  }
  w.push_back({reg::kSrbmGfxCntl, 0});
  w.push_back({reg::kSdma0TilingConfig + b, gb_addr_config & 0x70});
  w.push_back({reg::kSdma0SemWaitFailTimerCntl + b, 0});
  const uint32_t cntl = rb_size << 1;
  w.push_back({reg::kSdma0GfxRbCntl + b, cntl});
  w.push_back({reg::kSdma0GfxRbRptr + b, 0});
  w.push_back({reg::kSdma0GfxRbWptr + b, 0});
  w.push_back({reg::kSdma0GfxIbRptr + b, 0});
  w.push_back({reg::kSdma0GfxIbOffset + b, 0});
  w.push_back({reg::kSdma0GfxRbRptrAddrHi + b, static_cast<uint32_t>(c.writeback_address >> 32)});
  w.push_back({reg::kSdma0GfxRbRptrAddrLo + b, static_cast<uint32_t>(c.writeback_address)});
  w.push_back({reg::kSdma0GfxRbCntl + b, cntl | (1u << 12)});
  w.push_back({reg::kSdma0GfxRbBase + b, static_cast<uint32_t>(c.ring_address >> 8)});
  w.push_back({reg::kSdma0GfxRbBaseHi + b, static_cast<uint32_t>(c.ring_address >> 40)});
  if (publish != SdmaPublish::Register) {
    w.push_back({reg::kSdma0GfxRbWptr + b, 0});
    w.push_back({reg::kSdma0GfxDoorbell + b, (0x1E0u + engine) | (publish == SdmaPublish::Doorbell ? 1u << 28 : 0u)});
    w.push_back({reg::kSdma0GfxRbWptrPollAddrLo + b, static_cast<uint32_t>(c.writeback_address + 8)});
    w.push_back({reg::kSdma0GfxRbWptrPollAddrHi + b, static_cast<uint32_t>((c.writeback_address + 8) >> 32)});
    w.push_back({reg::kSdma0GfxRbWptrPollCntl + b, publish == SdmaPublish::Polled ? 1u : 0u});
    if (publish == SdmaPublish::Polled) w.push_back({reg::kSdma0GfxRbWptr + b, 0});
  }
  w.push_back({reg::kSdma0GfxRbCntl + b, cntl | (1u << 12) | 1});
  w.push_back({reg::kSdma0GfxIbCntl + b, 1});
  return w;
}

void check_writes(const std::vector<FakeAmdPolarisGpu::Write>& got, const std::vector<FakeAmdPolarisGpu::Write>& want, int line) {
  if (got.size() != want.size()) {
    printf("FAILED line %d: %zu writes, expected %zu\n", line, got.size(), want.size());
    ++g_failed;
  }
  for (uint64_t i = 0; i < got.size() && i < want.size(); ++i) {
    if (got[i].index != want[i].index || got[i].value != want[i].value) {
      printf("FAILED line %d: write %llu = [0x%x] 0x%x, expected [0x%x] 0x%x\n", line, (unsigned long long)i, got[i].index, got[i].value,
             want[i].index, want[i].value);
      ++g_failed;
      return;
    }
  }
}

void test_program_forms() {
  // SDMA 3 with doorbells (Polaris 10), both engines.
  {
    Machine m(Chip::Polaris10);
    CHECK(m.allocate(64 * 1024));
    m.gpu.poke(reg::kGbAddrConfig, 0x22011073);
    m.gpu.poke(reg::kSdma0GfxRbWptrPollCntl, 0x00401001);   // other poll-control bits are kept, ENABLE cleared
    m.gpu.clear_log();
    SdmaOptions options;
    CHECK(m.sdma.program(0, m.memory[0].config(), options) == SdmaStatus::Done);
    std::vector<FakeAmdPolarisGpu::Write> want = expected_program(0, m.memory[0].config(), 14, SdmaPublish::Doorbell, 0x22011073);
    want[want.size() - 3].value = 0x00401000;
    check_writes(m.gpu.writes(), want, __LINE__);
    m.gpu.clear_log();
    CHECK(m.sdma.program(1, m.memory[1].config(), options) == SdmaStatus::Done);
    check_writes(m.gpu.writes(), expected_program(1, m.memory[1].config(), 14, SdmaPublish::Doorbell, 0x22011073), __LINE__);
    CHECK(m.sdma.ring(1).publish_mode() == SdmaPublish::Doorbell);
    CHECK(m.sdma.ring(1).packets().hang_workaround_nop);
    CHECK(!m.sdma.ring(1).running());   // programmed, not started
  }
  // SR-IOV (Tonga): no doorbell, the shadow polled, WPTR written once more.
  {
    Machine m(Chip::Tonga);
    CHECK(m.allocate(4096));
    m.gpu.clear_log();
    SdmaOptions options;
    options.sriov = true;
    options.feature_version[0] = 20;
    CHECK(m.sdma.program(0, m.memory[0].config(), options) == SdmaStatus::Done);
    check_writes(m.gpu.writes(), expected_program(0, m.memory[0].config(), 10, SdmaPublish::Polled, 0), __LINE__);
    CHECK(m.sdma.ring(0).packets().burst_nop);
  }
  // SDMA 2.4 (Topaz): steps 2.1 to 2.7 and 2.10 only.
  {
    Machine m(Chip::Topaz);
    CHECK(m.allocate(8192));
    m.gpu.clear_log();
    CHECK(m.sdma.program(1, m.memory[1].config(), SdmaOptions{}) == SdmaStatus::Done);
    check_writes(m.gpu.writes(), expected_program(1, m.memory[1].config(), 11, SdmaPublish::Register, 0), __LINE__);
    CHECK(!m.sdma.ring(1).packets().hang_workaround_nop);
    CHECK(m.sdma.sdma24());
  }
  // Bad arguments write nothing.
  {
    Machine m(Chip::Polaris10);
    CHECK(m.allocate(4096));
    m.gpu.clear_log();
    SdmaRingConfig bad = m.memory[0].config();
    bad.ring = bad.ring.first(2048);
    CHECK(m.sdma.program(0, bad, SdmaOptions{}) == SdmaStatus::BadArgument);
    bad = m.memory[0].config();
    bad.ring_address += 0x80;
    CHECK(m.sdma.program(0, bad, SdmaOptions{}) == SdmaStatus::BadArgument);
    bad = m.memory[0].config();
    bad.writeback_address += 4;
    CHECK(m.sdma.program(0, bad, SdmaOptions{}) == SdmaStatus::BadArgument);
    bad = m.memory[0].config();
    bad.writeback = bad.writeback.first(16);
    CHECK(m.sdma.program(0, bad, SdmaOptions{}) == SdmaStatus::BadArgument);
    bad = m.memory[0].config();
    bad.ring_address = kMcAddressLimit - 0x800;
    CHECK(m.sdma.program(0, bad, SdmaOptions{}) == SdmaStatus::BadArgument);
    CHECK(m.sdma.program(2, m.memory[0].config(), SdmaOptions{}) == SdmaStatus::BadArgument);
    AmdPolarisSdma no_doorbells(m.access, nullptr);
    CHECK(no_doorbells.program(0, m.memory[0].config(), SdmaOptions{}) == SdmaStatus::BadArgument);
    CHECK(no_doorbells.start(m.rings(), SdmaOptions{}) == SdmaStatus::BadArgument);
    CHECK(m.sdma.start(m.rings().first(1), SdmaOptions{}) == SdmaStatus::BadArgument);
    CHECK(m.gpu.writes().empty());
    // Stoney has one engine: engine 1 is refused, one configuration is enough.
    Machine s(Chip::Stoney);
    CHECK(s.allocate(4096));
    s.gpu.clear_log();
    CHECK(s.sdma.engines() == 1);
    CHECK(s.sdma.program(1, s.memory[1].config(), SdmaOptions{}) == SdmaStatus::BadArgument);
    CHECK(s.gpu.writes().empty());
    CHECK(s.sdma.start(s.rings().first(1), SdmaOptions{}) == SdmaStatus::Done);
    CHECK(s.sdma.ring(0).running());
    CHECK(!s.sdma.ring(1).running());
    CHECK(s.gpu.writes_to(reg::kSdma0F32Cntl + 0x200).empty());
  }
}

void test_start_doorbell() {
  Machine m(Chip::Polaris10);
  CHECK(m.allocate());
  m.gpu.poke(reg::kSdma0F32Cntl, 0);
  m.gpu.poke(reg::kSdma0Cntl, 1u << 30);
  m.gpu.clear_log();
  SdmaOptions options;
  options.phase_quantum = 0x10000;
  CHECK(m.sdma.start(m.rings(), options) == SdmaStatus::Done);
  // Golden table first (golden_settings_polaris10_a11).
  const GoldenList golden = sdma_golden(Chip::Polaris10);
  CHECK(golden.count == 1);
  const std::vector<FakeAmdPolarisGpu::Write> w = m.gpu.writes();
  CHECK(!w.empty() && w[0].index == golden.tables[0][0].reg);
  // Halted before programming, released after, then context switching and the quanta, then the ring tests.
  for (uint32_t e = 0; e < 2; ++e) {
    const std::vector<uint32_t> halts = m.gpu.writes_to(reg::kSdma0F32Cntl + e * 0x200);
    CHECK(halts.size() == 2 && halts[0] == 1 && halts[1] == 0);
    CHECK_EQ(m.gpu.peek(reg::kSdma0Cntl + e * 0x200) & ((1u << 18) | (1u << 1)), (1u << 18) | (1u << 1));
    CHECK_EQ(m.gpu.peek(reg::kSdma0Phase0Quantum + e * 0x200), (0x8000u << 8) | 1);
    CHECK_EQ(m.gpu.peek(reg::kSdma0Phase1Quantum + e * 0x200), (0x8000u << 8) | 1);
    CHECK(m.sdma.ring(e).running());
    CHECK_EQ(load_shared_dword(m.memory[e].config().writeback, kSdmaWbTest), kRingTestValue);
    CHECK_EQ(m.engine.runs(e), 1);
    // The ring test: 5 dwords padded to 16, published as the byte offset 64.
    CHECK_EQ(m.sdma.ring(e).write_pointer(), 16);
    CHECK_EQ(m.sdma.ring(e).read_pointer(), 16);
  }
  CHECK_EQ(m.gpu.peek(reg::kSdma0Cntl) & (1u << 30), 1u << 30);   // other SDMA0_CNTL bits kept
  const std::vector<std::pair<uint32_t, uint32_t>> rung = m.doorbells.writes();
  CHECK(rung.size() == 2 && rung[0] == std::make_pair(0x1E0u, 64u) && rung[1] == std::make_pair(0x1E1u, 64u));
  CHECK_EQ(m.engine.unknown_packets(), 0);
  // No quantum: the quanta are not written.
  Machine n(Chip::Fiji);
  CHECK(n.allocate(4096));
  SdmaOptions none;
  none.phase_quantum = 0;
  CHECK(n.sdma.start(n.rings(), none) == SdmaStatus::Done);
  CHECK(n.gpu.writes_to(reg::kSdma0Phase0Quantum).empty());
  CHECK_EQ(n.gpu.peek(reg::kSdma0Cntl) & (1u << 18), 1u << 18);
  // Stop: both enables off, then halted; submissions refused.
  n.gpu.clear_log();
  n.sdma.stop();
  for (uint32_t e = 0; e < 2; ++e) {
    CHECK_EQ(n.gpu.peek(reg::kSdma0GfxRbCntl + e * 0x200) & 1, 0);
    CHECK_EQ(n.gpu.peek(reg::kSdma0GfxIbCntl + e * 0x200) & 1, 0);
    CHECK_EQ(n.gpu.peek(reg::kSdma0F32Cntl + e * 0x200) & 1, 1);
    CHECK(!n.sdma.ring(e).running());
  }
  const std::vector<FakeAmdPolarisGpu::Write> stop = n.gpu.writes();
  CHECK(stop.size() == 6 && stop[4].index == reg::kSdma0F32Cntl && stop[5].index == reg::kSdma0F32Cntl + 0x200);
  CHECK(n.sdma.ring(0).ring_test() == SdmaStatus::NotRunning);
  CHECK(n.sdma.ring(0).submit([](AmdPolarisCommandWriter& w, uint64_t) { return sdma_write_register(w, 0x1000, 1); }) ==
        SdmaStatus::NotRunning);
}

void test_start_failures() {
  // The engine takes nothing: the ring test times out and every engine is stopped again.
  Machine m(Chip::Polaris11);
  CHECK(m.allocate(4096));
  m.engine.stalled = true;
  CHECK(m.sdma.start(m.rings(), SdmaOptions{}) == SdmaStatus::Timeout);
  for (uint32_t e = 0; e < 2; ++e) {
    CHECK_EQ(m.gpu.peek(reg::kSdma0F32Cntl + e * 0x200) & 1, 1);
    CHECK_EQ(m.gpu.peek(reg::kSdma0GfxRbCntl + e * 0x200) & 1, 0);
    CHECK(!m.sdma.ring(e).running());
  }
  // A ring configuration that is invalid stops the start before anything is written.
  m.gpu.clear_log();
  Machine k(Chip::Polaris12);
  CHECK(k.allocate(4096));
  SdmaRingConfig configs[2] = {k.memory[0].config(), k.memory[1].config()};
  configs[1].ring_address += 0x40;
  k.gpu.clear_log();
  CHECK(k.sdma.start(ArrayView<const SdmaRingConfig>(configs, 2), SdmaOptions{}) == SdmaStatus::BadArgument);
  CHECK(k.gpu.writes().empty());
}

void test_start_topaz() {
  Machine m(Chip::Topaz, true);
  CHECK(m.allocate(4096));
  m.gpu.clear_log();
  CHECK(m.sdma.start(m.rings(), SdmaOptions{}) == SdmaStatus::Done);
  CHECK(m.gpu.writes_to(reg::kSdma0Cntl).empty());          // 7.8: no context-switch programming
  CHECK(m.gpu.writes_to(reg::kSdma0GfxDoorbell).empty());
  CHECK(m.gpu.writes_to(reg::kSdma0GfxRbWptrPollCntl).empty());
  CHECK(m.doorbells.writes().empty());
  for (uint32_t e = 0; e < 2; ++e) {
    const std::vector<uint32_t> wptr = m.gpu.writes_to(reg::kSdma0GfxRbWptr + e * 0x200);
    CHECK(wptr.size() == 2 && wptr[0] == 0 && wptr[1] == 64);   // step 2.5, then the ring test published through the register
    CHECK_EQ(m.sdma.ring(e).hardware_write_pointer(), 16);
    CHECK_EQ(load_shared_dword(m.memory[e].config().writeback, kSdmaWbTest), kRingTestValue);
  }
  // SDMA 2.4: no NOP before the FENCE.
  uint32_t sequence = 0;
  CHECK(m.sdma.ring(0).submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }, true, &sequence) == SdmaStatus::Done);
  CHECK_EQ(sequence, 1);
  CHECK(m.sdma.ring(0).fence_signaled(1));
  // The submission starts at dword 16 (after the padded ring test) with the FENCE itself.
  CHECK_EQ(load_shared_dword(m.memory[0].config().ring, 16 * 4), sdma::kOpFence);
  CHECK_EQ(load_shared_dword(m.memory[0].config().ring, 20 * 4), sdma::kOpTrap);
}

void test_start_polled() {
  Machine m(Chip::Fiji);
  CHECK(m.allocate(4096));
  // The engine looks at its shadow every 2 us of driver time.
  std::atomic<bool> polling{true};
  std::function<void()> tick = [&] {
    if (!polling) return;
    m.engine.poll(0);
    m.engine.poll(1);
    m.time.at(2, tick);
  };
  m.time.at(2, tick);
  SdmaOptions options;
  options.sriov = true;
  CHECK(m.sdma.start(m.rings(), options) == SdmaStatus::Done);
  CHECK(m.doorbells.writes().empty());
  for (uint32_t e = 0; e < 2; ++e) {
    CHECK_EQ(load_shared_dword(m.memory[e].config().writeback, kSdmaWbWptr), 64);
    CHECK_EQ(m.sdma.ring(e).hardware_write_pointer(), 16);
    CHECK_EQ(load_shared_dword(m.memory[e].config().writeback, kSdmaWbTest), kRingTestValue);
  }
  polling = false;
}

void test_submission() {
  Machine m(Chip::Polaris10);
  CHECK(m.allocate(4096));   // 1024 dwords
  CHECK(m.sdma.start(m.rings(), SdmaOptions{}) == SdmaStatus::Done);
  AmdPolarisSdmaRing& ring = m.sdma.ring(0);
  CHECK_EQ(ring.free_dwords(), 1023 - 0);
  // Fences, wrapping around the ring many times; every submission ends on a 16-dword boundary.
  hardware::driver::DmaBuffer target;
  CHECK(target.allocate(m.arena, 4096));
  const Optional<uint64_t> slot = m.gart.allocate(4096);
  CHECK(slot.has_value());
  CHECK(m.gart.map(slot.value(), target.bus(), 4096, pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable) == VmResult::Done);
  for (uint32_t i = 0; i < 300; ++i) {
    uint32_t sequence = 0;
    const uint32_t value = 0x1000 + i;
    const SdmaStatus status = ring.submit(
        [&](AmdPolarisCommandWriter& w, uint64_t) { return sdma_write_memory(w, slot.value() + 4 * (i % 1024), ArrayView<const uint32_t>(&value, 1)); },
        true, &sequence);
    CHECK(status == SdmaStatus::Done);
    CHECK_EQ(sequence, i + 1);
    CHECK_EQ(ring.write_pointer() % 16, 0);
    CHECK(ring.wait_fence(sequence));
  }
  CHECK_EQ(ring.last_sequence(), 300);
  CHECK_EQ(ring.fence_value(), 300);
  CHECK(ring.fence_signaled(299));
  CHECK(!ring.fence_signaled(301));
  CHECK_EQ(load_shared_dword(target.view(), 4 * 299), 0x1000 + 299);
  CHECK_EQ(m.engine.unknown_packets(), 0);
  CHECK_EQ(m.engine.traps(0), 300);
  // SDMA 3: a NOP before every FENCE.
  const std::vector<uint32_t> ops = m.engine.opcodes();
  for (uint64_t i = 1; i < ops.size(); ++i) {
    if (ops[i] == sdma::kOpFence) CHECK(ops[i - 1] == sdma::kOpNop);
  }
  // An empty submission publishes nothing.
  const uint64_t rung = m.doorbells.writes().size();
  CHECK(ring.submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }) == SdmaStatus::Done);
  CHECK_EQ(m.doorbells.writes().size(), rung);
  // The builder failing, or writing more than the staging area.
  CHECK(ring.submit([](AmdPolarisCommandWriter&, uint64_t) { return false; }) == SdmaStatus::BuildFailed);
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) {
          for (uint32_t i = 0; i < kSdmaStagingDwords + 1; ++i) {
            if (!w.room(1)) return true;   // the writer is failed now
            w.put(0);
          }
          return true;
        }) == SdmaStatus::BuildFailed);
  // More than the ring holds (1024 dwords of ring, 1000 of NOP built): too long, nothing published.
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) {
          if (!w.room(1020)) return false;
          for (uint32_t i = 0; i < 1020; ++i) w.put(0);
          return true;
        }) == SdmaStatus::TooLong);
  CHECK_EQ(m.doorbells.writes().size(), rung);
  // A staging writer filled to the end has no room for the fence.
  CHECK(ring.submit(
            [](AmdPolarisCommandWriter& w, uint64_t) {
              if (!w.room(kSdmaStagingDwords)) return false;
              for (uint32_t i = 0; i < kSdmaStagingDwords; ++i) w.put(0);
              return true;
            },
            true) == SdmaStatus::TooLong);
  CHECK_EQ(ring.last_sequence(), 300);
  // The engine stops taking work: the ring fills, then a submission waits usec_timeout and gives up without publishing.
  m.engine.stalled = true;
  uint32_t accepted = 0;
  SdmaStatus status = SdmaStatus::Done;
  while (status == SdmaStatus::Done && accepted < 100) {
    status = ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return sdma_write_register(w, 0x1000, 1); });
    accepted += status == SdmaStatus::Done;
  }
  CHECK(status == SdmaStatus::RingFull);
  CHECK_EQ(accepted, 63);   // 1023 free dwords hold 63 submissions of 16
  const uint64_t before = m.time.total_delay_us();
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return sdma_write_register(w, 0x1000, 1); }) == SdmaStatus::RingFull);
  CHECK(m.time.total_delay_us() - before >= kUsecTimeout);
  // A fence that never comes.
  m.engine.stalled = false;
  m.engine.drop_fences = true;
  uint32_t sequence = 0;
  m.engine.run(0, ring.write_pointer() << 2);   // the engine catches up
  CHECK(ring.submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }, true, &sequence) == SdmaStatus::Done);
  CHECK(!ring.wait_fence(sequence, 50));
  CHECK(!ring.fence_signaled(sequence));
  CHECK(m.gart.unmap(slot.value(), 4096) == VmResult::Done);
  CHECK(m.gart.release(slot.value()));
}

void test_ib_test() {
  Machine m(Chip::Carrizo);
  CHECK(m.allocate(4096));
  CHECK(m.sdma.start(m.rings(), SdmaOptions{}) == SdmaStatus::Done);
  AmdPolarisGartBuffer ib;
  CHECK(ib.allocate(m.arena, m.gart, 4096) == VmResult::Done);
  CHECK(m.sdma.ring(1).ib_test(ib.view(), ib.gpu_address()) == SdmaStatus::Done);
  CHECK_EQ(m.engine.indirect_buffers(), 1);
  // The IB holds WRITE LINEAR (5 words) and NOPs to 8.
  CHECK_EQ(load_shared_dword(ib.view(), 0), 2);
  CHECK_EQ(load_shared_dword(ib.view(), 12), 1);
  CHECK_EQ(load_shared_dword(ib.view(), 16), kRingTestValue);
  CHECK_EQ(load_shared_dword(ib.view(), 20), 0);
  // Bad IBs.
  CHECK(m.sdma.ring(1).ib_test(ib.view().first(16), ib.gpu_address()) == SdmaStatus::BadArgument);
  CHECK(m.sdma.ring(1).ib_test(ib.view(), ib.gpu_address() + 16) == SdmaStatus::BadArgument);
  // The fence never arrives.
  m.engine.drop_fences = true;
  CHECK(m.sdma.ring(1).ib_test(ib.view(), ib.gpu_address(), 100) == SdmaStatus::Timeout);
  m.engine.drop_fences = false;
  // The fence arrives but the slot holds something else.
  const SdmaRingConfig config = m.memory[1].config();
  m.engine.on_trap = [&](uint32_t) { store_shared_dword(config.writeback, kSdmaWbTest, 0x12345678); };
  CHECK(m.sdma.ring(1).ib_test(ib.view(), ib.gpu_address()) == SdmaStatus::WrongValue);
  m.engine.on_trap = nullptr;
  ib.release();
  CHECK(!m.gart.translate(ib.gpu_address()).has_value());
}

void test_reset_busy_interrupts() {
  Machine m(Chip::Polaris10);
  CHECK(m.allocate(4096));
  CHECK(m.sdma.start(m.rings(), SdmaOptions{}) == SdmaStatus::Done);
  // Trap enable.
  m.sdma.set_trap_interrupt(true);
  CHECK_EQ(m.gpu.peek(reg::kSdma0Cntl) & 1, 1);
  CHECK_EQ(m.gpu.peek(reg::kSdma0Cntl + 0x200) & 1, 1);
  m.sdma.set_trap_interrupt(false);
  CHECK_EQ(m.gpu.peek(reg::kSdma0Cntl) & 1, 0);
  CHECK_EQ(m.gpu.peek(reg::kSdma0Cntl) & (1u << 18), 1u << 18);
  // Busy and idle.
  m.gpu.poke(reg::kSrbmStatus2, 1u << 6);
  m.gpu.poke(reg::kSdma0StatusReg, 1);
  m.gpu.poke(reg::kSdma0StatusReg + 0x200, 1);
  CHECK(!m.sdma.busy(0));
  CHECK(m.sdma.busy(1));
  CHECK(m.sdma.idle(0));
  CHECK(!m.sdma.idle(1));
  m.gpu.poke(reg::kSdma0StatusReg, 0);
  CHECK(!m.sdma.idle(0));
  CHECK(!m.sdma.busy(2));
  // Interrupts: 224 with the ring ID of engine 1 queue 0; queue 1 belongs to user queues; 247 counted.
  AmdPolarisIhSources sources;
  CHECK(m.sdma.attach_interrupts(sources));
  CHECK(!m.sdma.attach_interrupts(sources));   // already attached: nothing changes
  uint32_t sequence = 0;
  CHECK(m.sdma.ring(1).submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }, true, &sequence) == SdmaStatus::Done);
  sources.dispatch(IhEntry{reg::kSrcSdmaTrap, 0, 1, 0, 0});
  CHECK_EQ(m.sdma.ring(1).traps(), 1);
  CHECK_EQ(m.sdma.ring(1).signaled_at_last_trap(), sequence);
  CHECK_EQ(m.sdma.ring(0).traps(), 0);
  sources.dispatch(IhEntry{reg::kSrcSdmaTrap, 0, 1 | (1u << 2), 0, 0});
  CHECK_EQ(m.sdma.ring(1).traps(), 1);
  sources.dispatch(IhEntry{reg::kSrcSdmaSrbmWrite, 0, 0, 0, 0});
  CHECK_EQ(m.sdma.illegal_register_writes(), 1);
  CHECK_EQ(sources.unhandled(), 0);
  m.sdma.detach_interrupts(sources);
  sources.dispatch(IhEntry{reg::kSrcSdmaTrap, 0, 0, 0, 0});
  CHECK_EQ(sources.unhandled(), 1);
  // A failure of the second registration takes the first one back.
  AmdPolarisIhSources taken;
  const IhHandler other{[](void*, const IhEntry&) {}, nullptr};
  CHECK(taken.add(reg::kSrcSdmaSrbmWrite, &other));
  CHECK(!m.sdma.attach_interrupts(taken));
  taken.dispatch(IhEntry{reg::kSrcSdmaTrap, 0, 0, 0, 0});
  CHECK_EQ(taken.unhandled(), 1);
  // Soft reset of engine 1 only: halt, SRBM_SOFT_RESET set, read, 50 us, clear, read, 50 us.
  m.gpu.poke(reg::kSrbmSoftReset, 0x100);
  m.gpu.clear_log();
  const uint64_t delays = m.time.total_delay_us();
  m.sdma.soft_reset(0x2);
  const std::vector<FakeAmdPolarisGpu::Write> w = m.gpu.writes();
  CHECK(w.size() == 3);
  if (w.size() == 3) {
    CHECK(w[0].index == reg::kSdma0F32Cntl + 0x200 && (w[0].value & 1) == 1);
    CHECK(w[1].index == reg::kSrbmSoftReset && w[1].value == (0x100u | (1u << 6)));
    CHECK(w[2].index == reg::kSrbmSoftReset && w[2].value == 0x100u);
  }
  CHECK_EQ(m.gpu.read_count(reg::kSrbmSoftReset), 3);
  CHECK_EQ(m.time.total_delay_us() - delays, 100);
  CHECK(m.sdma.ring(0).running());
  CHECK(!m.sdma.ring(1).running());
  // Both engines; then start brings them back.
  m.gpu.clear_log();
  m.sdma.soft_reset(0x3);
  CHECK(m.gpu.writes_to(reg::kSrbmSoftReset).front() == (0x100u | (1u << 6) | (1u << 20)));
  CHECK(!m.sdma.ring(0).running());
  m.gpu.clear_log();
  m.sdma.soft_reset(0x4);   // no such engine: nothing
  CHECK(m.gpu.writes().empty());
  CHECK(m.sdma.start(m.rings(), SdmaOptions{}) == SdmaStatus::Done);
  CHECK(m.sdma.ring(0).running() && m.sdma.ring(1).running());
}

void test_memory() {
  Machine m(Chip::Polaris10);
  AmdPolarisSdmaRingMemory memory;
  CHECK(memory.allocate(m.arena, m.gart, 2048) == VmResult::BadRange);
  CHECK(memory.allocate(m.arena, m.gart, 3 * 4096) == VmResult::BadRange);
  CHECK(memory.allocate(m.arena, m.gart, 2u << 20) == VmResult::BadRange);
  CHECK(memory.allocate(m.arena, m.gart, 8192) == VmResult::Done);
  const SdmaRingConfig& c = memory.config();
  CHECK(sdma_ring_config_valid(c));
  CHECK_EQ(c.ring.size(), 8192);
  CHECK_EQ(c.writeback_address, c.ring_address + 8192);
  CHECK(c.writeback.data() == c.ring.data() + 8192);
  CHECK(m.gart.translate(c.ring_address).has_value() && m.gart.translate(c.ring_address).value() == reinterpret_cast<uint64_t>(c.ring.data()));
  CHECK(m.gart.translate(c.writeback_address).value() == reinterpret_cast<uint64_t>(c.writeback.data()));
  const uint64_t address = c.ring_address;
  memory.release();
  CHECK(!m.gart.translate(address).has_value());
  CHECK(!sdma_ring_config_valid(memory.config()));
  // No DMA memory.
  fakepolaris::TestAllocator none;
  none.fail_at = 0;
  CHECK(memory.allocate(none, m.gart, 4096) == VmResult::OutOfMemory);
  // The GART window is full.
  const Optional<uint64_t> everything = m.gart.allocate(kGartBytes);
  CHECK(everything.has_value());
  CHECK(memory.allocate(m.arena, m.gart, 4096) == VmResult::NoSpace);
  CHECK(m.gart.release(everything.value()));
  AmdPolarisGartBuffer buffer;
  CHECK(buffer.allocate(m.arena, m.gart, 0) == VmResult::BadRange);
  CHECK(buffer.allocate(m.arena, m.gart, 100) == VmResult::Done);
  CHECK_EQ(buffer.size(), 4096);
  CHECK(buffer.valid());
  // Shared dwords: misaligned or outside offsets do nothing.
  store_shared_dword(buffer.view(), 2, 0x11111111);
  store_shared_dword(buffer.view(), 4096, 0x11111111);
  CHECK_EQ(load_shared_dword(buffer.view(), 2), 0);
  CHECK_EQ(load_shared_dword(buffer.view(), 4096), 0);
  CHECK_EQ(load_shared_dword(buffer.view(), 0), 0);
  store_shared_dword(buffer.view(), 4092, 0xA5A5A5A5);
  CHECK_EQ(load_shared_dword(buffer.view(), 4092), 0xA5A5A5A5);
}

// Several threads submit to one ring; the engine runs at each doorbell. Every write lands and the fences end at the last sequence.
void test_threads() {
  Machine m(Chip::Polaris10);
  CHECK(m.allocate(16384));
  CHECK(m.sdma.start(m.rings(), SdmaOptions{}) == SdmaStatus::Done);
  AmdPolarisGartBuffer target;
  CHECK(target.allocate(m.arena, m.gart, 4096) == VmResult::Done);
  constexpr uint32_t kThreads = 4, kEach = 200;
  std::atomic<uint32_t> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        const uint32_t value = (t << 16) | i;
        uint32_t sequence = 0;
        const SdmaStatus status = m.sdma.ring(0).submit(
            [&](AmdPolarisCommandWriter& w, uint64_t) {
              return sdma_write_memory(w, target.gpu_address(4 * (t * 256 + (i % 256))), ArrayView<const uint32_t>(&value, 1));
            },
            true, &sequence);
        if (status != SdmaStatus::Done || !m.sdma.ring(0).fence_signaled(sequence)) failures++;
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(m.sdma.ring(0).last_sequence(), kThreads * kEach);
  CHECK_EQ(m.sdma.ring(0).fence_value(), kThreads * kEach);
  for (uint32_t t = 0; t < kThreads; ++t) CHECK_EQ(load_shared_dword(target.view(), 4 * (t * 256 + (kEach - 1))), (t << 16) | (kEach - 1));
  CHECK_EQ(m.engine.unknown_packets(), 0);
  CHECK_EQ(m.engine.failed_polls(), 0);
  CHECK_EQ(m.engine.bad_addresses(), 0);
}

}  // namespace

int main() {
  test_phase_quantum();
  test_program_forms();
  test_start_doorbell();
  test_start_failures();
  test_start_topaz();
  test_start_polled();
  test_submission();
  test_ib_test();
  test_reset_busy_interrupts();
  test_memory();
  test_threads();
  if (g_failed) {
    printf("AmdPolarisSdmaTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisSdmaTest: all passed\n");
  return 0;
}
