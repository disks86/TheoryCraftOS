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

// Host test of the GFX8 command processor (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.4.7, 7.6, 10.1, 10.5 to 10.8, 14.3) against
// tests/FakeAmdPolarisCp.hpp: the queue assignment of every MEC layout with the KIQ choice, RLC_CP_SCHEDULERS, the MQD fields of 10.5
// with the "current register values", the direct commit order with the Tonga erratum, deactivation with its timeout, the graphics ring
// programming register by register (discrete, APU, Topaz), the whole start on five chips with the ring tests and the mapped queues, the
// IB tests, fences with the end-of-pipe interrupt, a full ring, over-long and failed builds, every refusal, the start failures (a stalled
// CP, a lost ring test) with the halt, the shutdown with its timeouts, the KIQ restart, the ring memory with an allocation failure at every
// index, the interrupt sources with their rollback, and several threads submitting to one ring.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisCp.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisCp.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisCp;
using fakepolaris::FakeAmdPolarisCpBar;
using fakepolaris::FakeAmdPolarisCpDoorbells;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisVram;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kGartStart = 0xFFF0000000ull;
constexpr uint64_t kGartBytes = 256ull << 20;

uint32_t word_of(uint32_t index) { return 128 + index - reg::kCpMqdBaseAddr; }

// `n` one-word NOPs.
bool pm4_nop(AmdPolarisCommandWriter& w, uint32_t n) {
  if (!w.room(n)) return false;
  for (uint32_t i = 0; i < n; ++i) w.put(kPm4NopPad);
  return true;
}

GfxConfig config_of(Chip chip) {
  GfxConfig config;
  BiosGfxCounts bios{4, 1, 2, 8, 9, 8};
  if (!gfx_config(chip_info(chip), chip_info(chip).apu || chip == Chip::Topaz || chip == Chip::Tonga || chip == Chip::Fiji ? nullptr : &bios,
                  &config)) {
    printf("FAILED: gfx_config\n");
  }
  return config;
}

// One chip: the register model behind the CP BAR, the GART, the CP model and its doorbells, the driver's CP, and the ring memory.
// Members are constructed in declaration order; `cp_model` keeps a reference to `gart` and uses it only after construction.
struct Machine {
  explicit Machine(Chip chip, bool doorbell_bar = true)
      : gpu(chip_info(chip).apu),
        cp_model(gpu, gart),
        bar(gpu, cp_model),
        access(bar, time, chip_info(chip)),
        table(kGartBytes / 4096 * 8),
        gart(access, table, 0xF400000000ull, GartPlacement{kGartStart, kGartBytes}, 0x9000),
        doorbells(cp_model),
        cp(access, doorbell_bar ? &doorbells : nullptr),
        gfx(config_of(chip)) {
    if (!gart.initialize()) printf("FAILED: GART initialize\n");
    gpu.poke(reg::kGrbmStatus2, kGrbmStatus2Idle);
    cp_model.check_mec_range = chip != Chip::Topaz && chip != Chip::Tonga;
    cp_model.on_end_of_pipe = [this](uint32_t ring) {
      IhEntry entry;
      entry.source = reg::kSrcCpEndOfPipe;
      entry.ring = ring;
      cp.handle(entry);
    };
  }
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  FakeAmdPolarisCp cp_model;
  FakeAmdPolarisCpBar bar;
  AmdPolarisAccess access;
  FakeAmdPolarisVram table;
  AmdPolarisGart gart;
  FakeAmdPolarisCpDoorbells doorbells;
  AmdPolarisCp cp;
  GfxConfig gfx;
  drivertest::DmaArena arena;
  AmdPolarisCpRingMemory graphics_memory, kiq_memory, compute_memory[kMaxKernelComputeRings];
  CpRingConfig compute_configs[kMaxKernelComputeRings];

  bool allocate(uint64_t graphics_bytes = kCpRingBytes) {
    if (graphics_memory.allocate(arena, gart, false, graphics_bytes) != VmResult::Done) return false;
    if (kiq_memory.allocate(arena, gart, true) != VmResult::Done) return false;
    for (uint32_t i = 0; i < cp.compute_count(); ++i) {
      if (compute_memory[i].allocate(arena, gart, true) != VmResult::Done) return false;
      compute_configs[i] = compute_memory[i].config();
    }
    return true;
  }
  CpStartConfig start_config() {
    CpStartConfig c;
    c.gfx = &gfx;
    c.raster = default_raster_config(access.info().chip);
    c.graphics = &graphics_memory.config();
    c.kiq = &kiq_memory.config();
    c.compute = ArrayView<const CpRingConfig>(compute_configs, cp.compute_count());
    return c;
  }
  // assign + allocate + start.
  CpStatus bring_up(uint32_t num_kcq = kDefaultKernelComputeRings) {
    if (cp.assign(num_kcq) != CpStatus::Done) return CpStatus::NoQueue;
    if (!allocate()) return CpStatus::BadArgument;
    return cp.start(start_config());
  }
};

void test_status_names() {
  CHECK(strcmp(cp_status_name(CpStatus::RingFull), "ring full") == 0 || strlen(cp_status_name(CpStatus::RingFull)) > 0);
  CHECK(strcmp(cp_status_name(CpStatus::Done), cp_status_name(CpStatus::Timeout)) != 0);
}

void test_assignment() {
  CpQueueAssignment a;
  // Two MECs, spread: ring i on pipe i % 4, queue i / 4; the KIQ on MEC2 pipe 1 queue 0 (pipes 2 and 3 of MEC2 are skipped).
  for (const Chip chip : {Chip::Polaris10, Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Polaris12, Chip::VegaM}) {
    CHECK(assign_cp_queues(chip_info(chip), 8, &a) == CpStatus::Done);
    CHECK(a.spread);
    CHECK_EQ(a.compute_count, 8);
    for (uint32_t i = 0; i < 8; ++i) {
      CHECK_EQ(a.compute[i].me, 1);
      CHECK_EQ(a.compute[i].pipe, i % 4);
      CHECK_EQ(a.compute[i].queue, i / 4);
    }
    CHECK_EQ(a.kiq.me, 2);
    CHECK_EQ(a.kiq.pipe, 1);
    CHECK_EQ(a.kiq.queue, 0);
  }
  // Polaris 11: MEC1 pipe 0, queues 0..7.
  CHECK(assign_cp_queues(chip_info(Chip::Polaris11), 8, &a) == CpStatus::Done);
  CHECK(!a.spread);
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK_EQ(a.compute[i].pipe, 0);
    CHECK_EQ(a.compute[i].queue, i);
  }
  CHECK_EQ(a.kiq.me, 2);
  CHECK_EQ(a.kiq.pipe, 1);
  // One MEC (Topaz, Stoney): pipe 0 queues, the KIQ on MEC1 pipe 3 queue 0.
  for (const Chip chip : {Chip::Topaz, Chip::Stoney}) {
    CHECK(assign_cp_queues(chip_info(chip), 8, &a) == CpStatus::Done);
    CHECK(!a.spread);
    CHECK_EQ(a.compute[7].queue, 7);
    CHECK_EQ(a.kiq.me, 1);
    CHECK_EQ(a.kiq.pipe, 3);
    CHECK_EQ(a.kiq.queue, 0);
  }
  // num_kcq out of range means 8; 0 and 3 are kept.
  CHECK(assign_cp_queues(chip_info(Chip::Polaris10), 9, &a) == CpStatus::Done);
  CHECK_EQ(a.compute_count, 8);
  CHECK(assign_cp_queues(chip_info(Chip::Polaris10), 0, &a) == CpStatus::Done);
  CHECK_EQ(a.compute_count, 0);
  CHECK(assign_cp_queues(chip_info(Chip::Polaris10), 3, &a) == CpStatus::Done);
  CHECK_EQ(a.compute_count, 3);
  CHECK_EQ(a.compute[2].pipe, 2);
  // RLC_CP_SCHEDULERS: queue | pipe << 3 | me << 5 in the low byte.
  CHECK_EQ(rlc_cp_schedulers_value(0xABCDEFFF, CpQueueId{2, 1, 0}), 0xABCDEF00u | 0x48u);
  CHECK_EQ(rlc_cp_schedulers_value(0, CpQueueId{1, 3, 0}), 0x38u);
  CHECK_EQ(compute_ring_doorbell(0), 0x10);
  CHECK_EQ(compute_ring_doorbell(7), 0x17);
}

void test_ring_config() {
  std::vector<uint8_t> ring(4096), wb(32), mqd(kMqdAllocationDwords * 4), eop(kEopBytes);
  CpRingConfig c;
  c.ring = ByteView(ring.data(), ring.size());
  c.ring_address = 0xFFF0000000ull;
  c.writeback = ByteView(wb.data(), wb.size());
  c.writeback_address = 0xFFF0001000ull;
  CHECK(cp_ring_config_valid(c, false));
  CHECK(!cp_ring_config_valid(c, true));
  c.mqd = ByteView(mqd.data(), mqd.size());
  c.mqd_address = 0xFFF0002000ull;
  c.eop = ByteView(eop.data(), eop.size());
  c.eop_address = 0xFFF0003000ull;
  CHECK(cp_ring_config_valid(c, true));
  CpRingConfig bad = c;
  bad.ring_address += 0x80;
  CHECK(!cp_ring_config_valid(bad, false));
  bad = c;
  bad.ring = ByteView(ring.data(), 3072);
  CHECK(!cp_ring_config_valid(bad, false));
  bad = c;
  bad.ring = ByteView(ring.data(), 2048);
  CHECK(!cp_ring_config_valid(bad, false));
  bad = c;
  bad.writeback_address += 4;
  CHECK(!cp_ring_config_valid(bad, false));
  bad = c;
  bad.writeback = ByteView(wb.data(), 16);
  CHECK(!cp_ring_config_valid(bad, false));
  bad = c;
  bad.mqd = ByteView(mqd.data(), mqd.size() - 4);
  CHECK(!cp_ring_config_valid(bad, true));
  bad = c;
  bad.eop_address += 0x10;
  CHECK(!cp_ring_config_valid(bad, true));
  bad = c;
  bad.ring_address = kMcAddressLimit;
  CHECK(!cp_ring_config_valid(bad, false));
}

void test_ring_memory() {
  Machine m(Chip::Polaris10);
  AmdPolarisCpRingMemory memory;
  CHECK(memory.allocate(m.arena, m.gart, true, 3000) == VmResult::BadRange);
  CHECK(memory.allocate(m.arena, m.gart, true, 2048) == VmResult::BadRange);
  CHECK(memory.allocate(m.arena, m.gart, true, 4u << 20) == VmResult::BadRange);
  CHECK(memory.allocate(m.arena, m.gart, true) == VmResult::Done);
  const CpRingConfig& c = memory.config();
  CHECK(cp_ring_config_valid(c, true));
  CHECK_EQ(c.ring.size(), kCpRingBytes);
  CHECK_EQ(c.writeback_address, c.ring_address + kCpRingBytes);
  CHECK_EQ(c.mqd_address, c.writeback_address + 4096);
  CHECK_EQ(c.eop_address, c.mqd_address + 4096);
  CHECK(m.gart.translate(c.eop_address).has_value());
  memory.release();
  CHECK_EQ(m.arena.live_device_allocations(), 0);
  CHECK(memory.config().ring.empty());
  // An allocation failure at every index: nothing left behind, then success.
  for (uint32_t n = 0;; ++n) {
    m.arena.fail_after(n);
    const VmResult r = memory.allocate(m.arena, m.gart, true);
    m.arena.clear_failures();
    if (r == VmResult::Done) {
      CHECK(n > 0);
      memory.release();
      break;
    }
    CHECK(memory.config().ring.empty());
    CHECK_EQ(m.arena.live_device_allocations(), 0);
    CHECK_EQ(m.arena.live_heap_allocations(), 0);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
  CHECK_EQ(m.arena.live_device_allocations(), 0);
}

MqdParams params_for(const CpRingConfig& c, CpQueueId id, uint32_t doorbell, bool kiq, bool high) {
  MqdParams p;
  p.id = id;
  p.doorbell = doorbell;
  p.kiq = kiq;
  p.high_priority = high;
  p.mqd_address = c.mqd_address;
  p.eop_address = c.eop_address;
  p.ring_address = c.ring_address;
  p.ring_bytes = c.ring.size();
  p.rptr_address = c.writeback_address + kCpWbRptr;
  p.wptr_address = c.writeback_address + kCpWbWptr;
  return p;
}

void test_mqd_init() {
  Machine m(Chip::Polaris10);
  AmdPolarisCpRingMemory memory;
  CHECK(memory.allocate(m.arena, m.gart, true) == VmResult::Done);
  const CpRingConfig& c = memory.config();
  const uint32_t srbm = 1u | (1u << 2) | (2u << 8);   // MEC1 pipe 1 queue 2
  m.gpu.poke_srbm(reg::kCpHqdPqRptr, srbm, 0x33);
  m.gpu.poke_srbm(reg::kCpHqdEopControl, srbm, 0xFFFF0000u);
  m.gpu.poke_srbm(reg::kCpHqdPqControl, srbm, 1u << 23);   // PQ_ATC, not touched by the table
  std::vector<uint32_t> mqd(kMqdAllocationDwords, 0x5A5A5A5A);
  {
    AmdPolarisAccess::SrbmSelection selection(m.access, 1, 1, 2, 0);
    CHECK(mqd_init(m.access, params_for(c, CpQueueId{1, 1, 2}, 0x12, false, true), ArrayView<uint32_t>(mqd.data(), mqd.size())));
  }
  CHECK_EQ(m.gpu.peek(reg::kSrbmGfxCntl), 0);
  CHECK_EQ(mqd[0], kMqdHeader);
  CHECK_EQ(mqd[11], 1);            // compute_pipelinestat_enable
  CHECK_EQ(mqd[23], 0xFFFFFFFF);   // compute_static_thread_mgmt_se0
  CHECK_EQ(mqd[24], 0xFFFFFFFF);
  CHECK_EQ(mqd[reg::vi_mqd_allocation::kDynamicCuMask], 0xFFFFFFFF);
  CHECK_EQ(mqd[reg::vi_mqd_allocation::kDynamicRbMask], 0xFFFFFFFF);
  CHECK_EQ(mqd[300], 0);   // zeroed outside the register block
  CHECK_EQ(mqd[word_of(reg::kCpHqdPqRptr)], 0x33);   // the current value
  CHECK_EQ(mqd[word_of(reg::kCpHqdPqWptr)], 0);
  CHECK_EQ(mqd[word_of(reg::kCpHqdEopControl)], 0xFFFF0000u | 9u);   // 1024 dwords: EOP_SIZE log2 - 1
  CHECK_EQ(mqd[word_of(reg::kCpMqdBaseAddr)], static_cast<uint32_t>(c.mqd_address));
  CHECK_EQ(mqd[word_of(reg::kCpMqdBaseAddr) + 1], static_cast<uint32_t>(c.mqd_address >> 32));
  CHECK_EQ(mqd[word_of(reg::kCpHqdPqBase)], static_cast<uint32_t>(c.ring_address >> 8));
  CHECK_EQ(mqd[word_of(reg::kCpHqdPqBaseHi)], static_cast<uint32_t>(c.ring_address >> 40));
  const uint32_t control = mqd[word_of(reg::kCpHqdPqControl)];
  CHECK_EQ(reg::kCpHqdPqControl_QueueSize.take(control), 13);   // 16384 dwords
  CHECK_EQ(reg::kCpHqdPqControl_RptrBlockSize.take(control), 9);
  CHECK_EQ(reg::kCpHqdPqControl_PrivState.take(control), 1);
  CHECK_EQ(reg::kCpHqdPqControl_KmdQueue.take(control), 1);
  CHECK_EQ(reg::kCpHqdPqControl_PqAtc.take(control), 1);
  CHECK_EQ(mqd[word_of(reg::kCpHqdPqRptrReportAddr)], static_cast<uint32_t>(c.writeback_address));
  const uint32_t bell = mqd[word_of(reg::kCpHqdPqDoorbellControl)];
  CHECK_EQ(reg::kCpHqdPqDoorbellControl_DoorbellOffset.take(bell), 0x12);
  CHECK_EQ(reg::kCpHqdPqDoorbellControl_DoorbellEn.take(bell), 1);
  CHECK_EQ(reg::kCpHqdPersistentState_PreloadSize.take(mqd[word_of(reg::kCpHqdPersistentState)]), kMqdPreloadSize);
  CHECK_EQ(reg::kCpHqdIbControl_MinIbAvailSize.take(mqd[word_of(reg::kCpHqdIbControl)]), 3);
  CHECK_EQ(reg::kCpHqdIbControl_Mtype.take(mqd[word_of(reg::kCpHqdIbControl)]), kMtypeUc);
  const uint32_t quantum = mqd[word_of(reg::kCpHqdQuantum)];
  CHECK_EQ(quantum, 1u | 1u << 4 | 10u << 8);
  CHECK_EQ(mqd[word_of(reg::kCpHqdPipePriority)], 2);
  CHECK_EQ(mqd[word_of(reg::kCpHqdQueuePriority)], 15);
  CHECK_EQ(mqd[word_of(reg::kCpHqdActive)], 0);
  CHECK_EQ(mqd[word_of(reg::kCpHqdVmid)], 0);
  uint32_t w = 0;
  CHECK(mqd_word_of_register(reg::kCpHqdEopDones, &w));
  CHECK_EQ(w, 181);
  CHECK(!mqd_word_of_register(reg::kCpMqdBaseAddr - 1, &w));
  CHECK(!mqd_word_of_register(reg::kCpHqdEopDones + 1, &w));
  // The KIQ: no quantum, active, normal priority.
  CHECK(mqd_init(m.access, params_for(c, CpQueueId{2, 1, 0}, 0, true, false), ArrayView<uint32_t>(mqd.data(), mqd.size())));
  CHECK_EQ(mqd[word_of(reg::kCpHqdQuantum)], 0);
  CHECK_EQ(mqd[word_of(reg::kCpHqdActive)], 1);
  CHECK_EQ(mqd[word_of(reg::kCpHqdPipePriority)], 0);
  // Refusals: nothing read.
  const uint64_t reads = m.gpu.read_count(reg::kCpHqdVmid);
  std::vector<uint32_t> keep(kMqdAllocationDwords, 7);
  ArrayView<uint32_t> view(keep.data(), keep.size());
  MqdParams p = params_for(c, CpQueueId{3, 0, 0}, 0x10, false, false);
  CHECK(!mqd_init(m.access, p, view));
  p = params_for(c, CpQueueId{1, 4, 0}, 0x10, false, false);
  CHECK(!mqd_init(m.access, p, view));
  p = params_for(c, CpQueueId{1, 0, 8}, 0x10, false, false);
  CHECK(!mqd_init(m.access, p, view));
  p = params_for(c, CpQueueId{1, 0, 0}, 0x10, false, false);
  p.ring_bytes = 6000;
  CHECK(!mqd_init(m.access, p, view));
  p = params_for(c, CpQueueId{1, 0, 0}, 0x10, false, false);
  p.eop_address += 4;
  CHECK(!mqd_init(m.access, p, view));
  p = params_for(c, CpQueueId{1, 0, 0}, 0x10, false, false);
  p.rptr_address += 2;
  CHECK(!mqd_init(m.access, p, view));
  p = params_for(c, CpQueueId{1, 0, 0}, 0x10, false, false);
  CHECK(!mqd_init(m.access, p, view.first(kMqdAllocationDwords - 1)));
  CHECK_EQ(m.gpu.read_count(reg::kCpHqdVmid), reads);
  CHECK_EQ(keep[0], 7);
  memory.release();
}

void test_mqd_commit() {
  for (const bool tonga : {false, true}) {
    Machine m(tonga ? Chip::Tonga : Chip::Polaris10);
    std::vector<uint32_t> mqd(kMqdAllocationDwords);
    for (uint32_t i = 0; i < mqd.size(); ++i) mqd[i] = 0x1000 + i;
    m.gpu.poke(reg::kCpPqWptrPollCntl, 0x80000123u);
    m.gpu.clear_log();
    mqd_commit(m.access, ArrayView<const uint32_t>(mqd.data(), mqd.size()), tonga);
    std::vector<FakeAmdPolarisGpu::Write> want;
    want.push_back({reg::kCpPqWptrPollCntl, 0x123});
    for (uint32_t r = reg::kCpHqdVmid; r <= reg::kCpHqdEopControl; ++r) want.push_back({r, mqd[word_of(r)]});
    if (!tonga) {
      for (const uint32_t r : {reg::kCpHqdEopRptr, reg::kCpHqdEopWptr, reg::kCpHqdEopWptrMem}) want.push_back({r, mqd[word_of(r)]});
    }
    for (uint32_t r = reg::kCpHqdEopEvents; r <= reg::kCpHqdError; ++r) want.push_back({r, mqd[word_of(r)]});
    for (uint32_t r = reg::kCpMqdBaseAddr; r <= reg::kCpHqdActive; ++r) want.push_back({r, mqd[word_of(r)]});
    const auto got = m.gpu.writes();
    CHECK_EQ(got.size(), want.size());
    for (uint64_t i = 0; i < got.size() && i < want.size(); ++i) {
      if (got[i].index != want[i].index || got[i].value != want[i].value) {
        printf("FAILED commit (tonga %d) write %llu: 0x%x = 0x%x, expected 0x%x = 0x%x\n", tonga, (unsigned long long)i, got[i].index,
               got[i].value, want[i].index, want[i].value);
        ++g_failed;
        break;
      }
    }
    // A short MQD: nothing.
    m.gpu.clear_log();
    mqd_commit(m.access, ArrayView<const uint32_t>(mqd.data(), 100), tonga);
    CHECK(m.gpu.writes().empty());
  }
}

void test_mqd_deactivate() {
  Machine m(Chip::Polaris10);
  const uint32_t srbm = 2u | (1u << 2);   // MEC1 pipe 2 queue 0
  m.gpu.poke_srbm(reg::kCpHqdActive, srbm, 1);
  m.gpu.poke_srbm(reg::kCpHqdPqRptr, srbm, 0x40);
  {
    AmdPolarisAccess::SrbmSelection selection(m.access, 1, 2, 0, 0);
    CHECK(mqd_deactivate(m.access, kDequeueDrain));
  }
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, srbm), 0);
  const auto requests = m.gpu.writes_to_srbm(reg::kCpHqdDequeueRequest, srbm);
  CHECK_EQ(requests.size(), 2);
  if (requests.size() == 2) {
    CHECK_EQ(requests[0], kDequeueDrain);
    CHECK_EQ(requests[1], 0);
  }
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdPqRptr, srbm), 0);
  CHECK_EQ(m.gpu.writes_to_srbm(reg::kCpHqdPqWptr, srbm).size(), 1);
  // Inactive already: no request, the registers cleared.
  m.gpu.clear_log();
  {
    AmdPolarisAccess::SrbmSelection selection(m.access, 1, 2, 0, 0);
    CHECK(mqd_deactivate(m.access, kDequeueResetWaves));
  }
  const auto again = m.gpu.writes_to_srbm(reg::kCpHqdDequeueRequest, srbm);
  CHECK_EQ(again.size(), 1);
  if (!again.empty()) CHECK_EQ(again[0], 0);
  // Stuck: false after usec_timeout, the three registers cleared all the same.
  m.cp_model.dequeue_stuck = true;
  m.gpu.poke_srbm(reg::kCpHqdActive, srbm, 1);
  m.gpu.poke_srbm(reg::kCpHqdPqRptr, srbm, 0x40);
  const uint64_t before = m.time.now_us();
  {
    AmdPolarisAccess::SrbmSelection selection(m.access, 1, 2, 0, 0);
    CHECK(!mqd_deactivate(m.access, kDequeueResetWaves));
  }
  CHECK(m.time.now_us() - before >= kUsecTimeout);
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdPqRptr, srbm), 0);
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdDequeueRequest, srbm), 0);
}

std::vector<FakeAmdPolarisGpu::Write> expected_graphics(Machine& m, const CpRingConfig& c, uint32_t cp_me_cntl_before) {
  const Chip chip = m.access.info().chip;
  const uint32_t bufsz = 13;   // 64 KiB / 8
  const uint32_t cntl = bufsz | (bufsz - 2) << 8 | 3u << 15 | 1u << 22;
  std::vector<FakeAmdPolarisGpu::Write> w = {
      {reg::kCpRbWptrDelay, 0},
      {reg::kCpRbVmid, 0},
      {reg::kCpRb0Cntl, cntl},
      {reg::kCpRb0Cntl, cntl | 1u << 31},
      {reg::kCpRb0Wptr, 0},
      {reg::kCpRb0RptrAddr, static_cast<uint32_t>(c.writeback_address)},
      {reg::kCpRb0RptrAddrHi, static_cast<uint32_t>(c.writeback_address >> 32) & 0xFF},
      {reg::kCpRbWptrPollAddrLo, static_cast<uint32_t>(c.writeback_address + 8)},
      {reg::kCpRbWptrPollAddrHi, static_cast<uint32_t>((c.writeback_address + 8) >> 32) & 0xFF},
      {reg::kCpRb0Cntl, cntl},
      {reg::kCpRb0Base, static_cast<uint32_t>(c.ring_address >> 8)},
      {reg::kCpRb0BaseHi, static_cast<uint32_t>(c.ring_address >> 40)},
  };
  if (chip != Chip::Topaz) {
    w.push_back({reg::kCpRbDoorbellControl, 0x20u << 2 | 1u << 30});
    if (!m.access.info().apu) {
      w.push_back({reg::kCpRbDoorbellRangeLower, 0x20u << 2});
      w.push_back({reg::kCpRbDoorbellRangeUpper, 0x1FFFFFu << 2});
    }
  }
  w.push_back({reg::kCpMaxContext, m.gfx.hw_contexts - 1});
  w.push_back({reg::kCpEndianSwap, 0});
  w.push_back({reg::kCpDeviceId, 1});
  w.push_back({reg::kCpMeCntl, cp_me_cntl_before & ~((1u << 24) | (1u << 26) | (1u << 28))});
  return w;
}

void test_program_graphics() {
  for (const Chip chip : {Chip::Polaris10, Chip::Carrizo, Chip::Topaz}) {
    Machine m(chip);
    AmdPolarisCpRingMemory memory;
    CHECK(memory.allocate(m.arena, m.gart, false) == VmResult::Done);
    m.gpu.poke(reg::kCpMeCntl, 0x15000000u);
    m.gpu.poke(reg::kCpRbDoorbellControl, 1u << 31);   // DOORBELL_HIT cleared by the update
    m.gpu.clear_log();
    const uint64_t before = m.time.total_delay_us();
    CHECK(m.cp.program_graphics(memory.config(), m.gfx) == CpStatus::Done);
    CHECK(m.time.total_delay_us() - before >= kCpRptrSettleUs + kCpUnhaltDelayUs);
    const auto want = expected_graphics(m, memory.config(), 0x15000000u);
    const auto got = m.gpu.writes();
    CHECK_EQ(got.size(), want.size());
    for (uint64_t i = 0; i < got.size() && i < want.size(); ++i) {
      if (got[i].index != want[i].index || got[i].value != want[i].value) {
        printf("FAILED graphics (chip %u) write %llu: 0x%x = 0x%x, expected 0x%x = 0x%x\n", static_cast<unsigned>(chip),
               (unsigned long long)i, got[i].index, got[i].value, want[i].index, want[i].value);
        ++g_failed;
        break;
      }
    }
    // The ring is all one-word NOPs and runs.
    for (uint64_t i = 0; i < memory.config().ring.size(); i += 4096) CHECK_EQ(load_shared_dword(memory.config().ring, i), kPm4NopPad);
    CHECK(m.cp.graphics().running());
    CHECK(m.cp.graphics().ring_test() == CpStatus::Done);
    CHECK_EQ(m.gpu.peek(reg::kScratchReg0), kRingTestValue);
    if (chip == Chip::Topaz) {
      CHECK(m.doorbells.writes().empty());
      CHECK(m.gpu.read_count(reg::kCpRb0Wptr) >= 1);   // the read-back
    } else {
      CHECK_EQ(m.doorbells.writes().size(), 1);
      if (!m.doorbells.writes().empty()) CHECK_EQ(m.doorbells.writes()[0].first, 0x20);
    }
    // Refusals.
    m.gpu.clear_log();
    CpRingConfig bad = memory.config();
    bad.ring_address += 4;
    CHECK(m.cp.program_graphics(bad, m.gfx) == CpStatus::BadArgument);
    GfxConfig no_contexts = m.gfx;
    no_contexts.hw_contexts = 0;
    CHECK(m.cp.program_graphics(memory.config(), no_contexts) == CpStatus::BadArgument);
    CHECK(m.gpu.writes().empty());
    memory.release();
  }
  // No doorbell BAR: refused except on Topaz.
  {
    Machine m(Chip::Polaris10, false);
    AmdPolarisCpRingMemory memory;
    CHECK(memory.allocate(m.arena, m.gart, false) == VmResult::Done);
    CHECK(m.cp.program_graphics(memory.config(), m.gfx) == CpStatus::BadArgument);
    CHECK(m.cp.start_kiq(memory.config()) == CpStatus::BadArgument);
  }
  {
    Machine m(Chip::Topaz, false);
    AmdPolarisCpRingMemory memory;
    CHECK(memory.allocate(m.arena, m.gart, false) == VmResult::Done);
    CHECK(m.cp.program_graphics(memory.config(), m.gfx) == CpStatus::Done);
  }
}

void test_start(Chip chip) {
  Machine m(chip);
  m.gpu.poke(reg::kRlcCpSchedulers, 0x12345600u);
  CHECK(m.bring_up() == CpStatus::Done);
  const CpQueueAssignment& q = m.cp.queues();
  // The KIQ scheduler entry, written twice.
  const auto schedulers = m.gpu.writes_to(reg::kRlcCpSchedulers);
  CHECK_EQ(schedulers.size(), 2);
  if (schedulers.size() == 2) {
    CHECK_EQ(schedulers[0], rlc_cp_schedulers_value(0x12345600u, q.kiq));
    CHECK_EQ(schedulers[1], rlc_cp_schedulers_value(0x12345600u, q.kiq) | 0x80);
  }
  // The KIQ committed directly and active on its queue.
  const uint32_t kiq_srbm = q.kiq.pipe | q.kiq.me << 2 | q.kiq.queue << 8;
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, kiq_srbm), 1);
  CHECK_EQ(reg::kCpHqdPqDoorbellControl_DoorbellOffset.take(m.gpu.peek_srbm(reg::kCpHqdPqDoorbellControl, kiq_srbm)), 0);
  // The clear-state stream ran on the graphics ring.
  uint32_t context_words = 2;   // the raster pair
  for (const tables::ClearStateExtent& e : tables::kClearStateExtents) context_words += e.count;
  CHECK_EQ(m.cp_model.context_writes(), context_words);
  CHECK_EQ(m.cp_model.context_register(0xA0D4), default_raster_config(chip).config);
  const std::vector<uint32_t> base = m.cp_model.set_base();
  CHECK(base == std::vector<uint32_t>({3, 0x8000, 0x8000}));
  // The compute queues mapped through the KIQ.
  uint64_t mask = 0;
  for (uint32_t i = 0; i < q.compute_count; ++i) mask |= kiq_queue_bit(q.compute[i].me, q.compute[i].pipe, q.compute[i].queue);
  CHECK_EQ(m.cp_model.queue_mask(), mask);
  CHECK_EQ(m.cp_model.set_resources(), 1);
  const auto mapped = m.cp_model.mapped();
  CHECK_EQ(mapped.size(), q.compute_count);
  for (const auto& entry : mapped) {
    const uint32_t i = entry.doorbell - 0x10;
    CHECK(i < q.compute_count);
    if (i >= q.compute_count) continue;
    CHECK_EQ(entry.me, q.compute[i].me);
    CHECK_EQ(entry.pipe, q.compute[i].pipe);
    CHECK_EQ(entry.queue, q.compute[i].queue);
    CHECK_EQ(entry.mqd, m.compute_memory[i].config().mqd_address);
    CHECK_EQ(entry.wptr, m.compute_memory[i].config().writeback_address + kCpWbWptr);
    CHECK(m.cp.compute(i).running());
    CHECK_EQ(m.cp_model.runs(entry.doorbell), 1);   // the ring test
  }
  CHECK_EQ(m.cp_model.bad_mqds(), 0);
  CHECK_EQ(m.cp_model.unknown_packets(), 0);
  CHECK_EQ(m.cp_model.bad_addresses(), 0);
  CHECK_EQ(m.doorbells.violations(), 0);
  // The MEC doorbell range (not Topaz or Tonga) and the doorbell enable.
  const bool range = chip != Chip::Topaz && chip != Chip::Tonga;
  CHECK_EQ(m.gpu.writes_to(reg::kCpMecDoorbellRangeLower).size(), range ? 1 : 0);
  if (range) CHECK_EQ(m.gpu.peek(reg::kCpMecDoorbellRangeUpper), 0x17u << 2);
  CHECK_EQ(m.gpu.peek(reg::kCpPqStatus) & 2, 2);
  CHECK_EQ(m.gpu.peek(reg::kCpMecCntl), 0);
  CHECK_EQ(m.gpu.peek(reg::kScratchReg0), kRingTestValue);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & idle_busy_interrupt_bits(), idle_busy_interrupt_bits());
  if (!chip_info(chip).apu) {
    // Step 1 turned them off first.
    const auto ints = m.gpu.writes_to(reg::kCpIntCntlRing0);
    CHECK(!ints.empty());
    if (!ints.empty()) CHECK_EQ(ints[0] & idle_busy_interrupt_bits(), 0);
  }
  // The order of 7.4.7: KIQ before the graphics ring, the graphics ring before the MEC un-halt.
  const auto all = m.gpu.writes();
  auto first = [&](uint32_t index) {
    for (uint64_t i = 0; i < all.size(); ++i) if (all[i].index == index) return i;
    return uint64_t{~0ull};
  };
  CHECK(first(reg::kRlcCpSchedulers) < first(reg::kCpRb0Cntl));
  CHECK(first(reg::kCpRb0Cntl) < first(reg::kCpMecCntl));
  CHECK(first(reg::kCpMecCntl) < first(reg::kCpPqStatus));

  // IB tests on the graphics ring and a compute ring; the KIQ refuses.
  AmdPolarisGartBuffer ib;
  CHECK(ib.allocate(m.arena, m.gart, 4096) == VmResult::Done);
  CHECK(m.cp.graphics().ib_test(ib.view(), ib.gpu_address()) == CpStatus::Done);
  if (m.cp.compute_count() > 0) CHECK(m.cp.compute(0).ib_test(ib.view(), ib.gpu_address()) == CpStatus::Done);
  CHECK(m.cp.kiq().ib_test(ib.view(), ib.gpu_address()) == CpStatus::BadArgument);
  CHECK(m.cp.graphics().ib_test(ib.view().first(16), ib.gpu_address()) == CpStatus::BadArgument);
  CHECK(m.cp.graphics().ib_test(ib.view(), ib.gpu_address() + 4) == CpStatus::BadArgument);
  CHECK_EQ(m.cp_model.invalid_compute_ibs(), 0);
  CHECK(m.cp_model.ibs() >= 1);
  // Fences on each ring with the end-of-pipe interrupt.
  uint32_t seq = 0;
  const uint64_t eops = m.cp.graphics().end_of_pipe_interrupts();
  CHECK(m.cp.graphics().submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }, true, &seq) == CpStatus::Done);
  CHECK(m.cp.graphics().fence_signaled(seq));
  CHECK(m.cp.graphics().wait_fence(seq));
  CHECK_EQ(m.cp.graphics().end_of_pipe_interrupts(), eops + 1);
  CHECK_EQ(m.cp.graphics().signaled_at_last_interrupt(), seq);
  CHECK_EQ(m.cp.graphics().read_pointer(), m.cp.graphics().write_pointer());
  CHECK_EQ(m.cp.graphics().write_pointer() % 256, 0);
  for (uint32_t i = 0; i < m.cp.compute_count(); ++i) {
    AmdPolarisCpRing& ring = m.cp.compute(i);
    const uint64_t before = ring.end_of_pipe_interrupts();
    CHECK(ring.submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }, true, &seq) == CpStatus::Done);
    CHECK(ring.wait_fence(seq));
    CHECK_EQ(ring.end_of_pipe_interrupts(), before + 1);
  }
  CHECK(m.cp.kiq().submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }, true, &seq) == CpStatus::Done);
  CHECK(m.cp.kiq().wait_fence(seq));
  // An empty submission without a fence writes nothing.
  const uint32_t wptr = m.cp.graphics().write_pointer();
  CHECK(m.cp.graphics().submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }) == CpStatus::Done);
  CHECK_EQ(m.cp.graphics().write_pointer(), wptr);

  // The shutdown of 7.6.
  m.gpu.clear_log();
  CHECK(m.cp.stop(m.gfx, false) == CpStatus::Done);
  const auto unmapped = m.cp_model.unmapped();
  CHECK_EQ(unmapped.size(), q.compute_count);
  for (uint32_t i = 0; i < unmapped.size(); ++i) CHECK_EQ(unmapped[i], 0x10 + i);
  CHECK(m.cp_model.mapped().empty());
  CHECK_EQ(m.gpu.peek(reg::kCpMeCntl) & 0x15000000u, 0x15000000u);
  CHECK_EQ(m.gpu.peek(reg::kCpMecCntl), (1u << 28) | (1u << 30));
  CHECK_EQ(m.gpu.peek(reg::kRlcCntl) & 1, 0);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & ((1u << 22) | (1u << 23)), 0);
  CHECK(!m.cp.graphics().running());
  CHECK(!m.cp.kiq().running());
  CHECK(m.cp.graphics().submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, 4); }) == CpStatus::NotRunning);
  CHECK(m.cp.graphics().ring_test() == CpStatus::NotRunning);
  CHECK(m.cp.graphics().ib_test(ib.view(), ib.gpu_address()) == CpStatus::NotRunning);
  CHECK(m.cp.unmap_compute() == CpStatus::NotRunning);
  ib.release();
}

void test_start_failures() {
  {
    Machine m(Chip::Polaris10);
    CHECK(m.cp.assign() == CpStatus::Done);
    CHECK(m.allocate());
    m.gpu.clear_log();
    CpStartConfig c = m.start_config();
    c.gfx = nullptr;
    CHECK(m.cp.start(c) == CpStatus::BadArgument);
    c = m.start_config();
    c.compute = c.compute.first(3);
    CHECK(m.cp.start(c) == CpStatus::BadArgument);
    CHECK(m.gpu.writes().empty());
    CHECK(m.cp.start_compute(m.start_config().compute) == CpStatus::NotRunning);   // the KIQ is not running
    CHECK(m.cp.restart_kiq() == CpStatus::BadArgument);
    CpRingConfig bad = m.kiq_memory.config();
    bad.mqd = ByteView();
    CHECK(m.cp.start_kiq(bad) == CpStatus::BadArgument);
  }
  {
    // The CP does nothing: the first ring test that waits (the KIQ's in step 4) times out, the CP is halted.
    Machine m(Chip::Polaris10);
    m.cp_model.stalled = true;
    CHECK(m.bring_up() == CpStatus::Timeout);
    CHECK_EQ(m.gpu.peek(reg::kCpMeCntl) & 0x15000000u, 0x15000000u);
    CHECK_EQ(m.gpu.peek(reg::kCpMecCntl), (1u << 28) | (1u << 30));
    CHECK(!m.cp.graphics().running());
    CHECK(!m.cp.kiq().running());
    for (uint32_t i = 0; i < m.cp.compute_count(); ++i) CHECK(!m.cp.compute(i).running());
    CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & idle_busy_interrupt_bits(), 0);
  }
  {
    // SCRATCH_REG0 never written: Timeout.
    Machine m(Chip::Polaris11);
    m.cp_model.ignore_scratch = true;
    CHECK(m.bring_up() == CpStatus::Timeout);
    CHECK(!m.cp.graphics().running());
  }
  {
    // Tonga does not program the MEC doorbell range; a CP that checked it would drop the compute doorbells: the compute ring tests
    // time out (the KIQ's doorbell 0 lies in the empty range 0..0).
    Machine m(Chip::Tonga);
    m.cp_model.check_mec_range = true;
    CHECK(m.bring_up() == CpStatus::Timeout);
    CHECK(m.cp_model.dropped_doorbells() > 0);
    CHECK(!m.cp.compute(0).running());
  }
  {
    // No compute rings: the KIQ alone.
    Machine m(Chip::Polaris10);
    CHECK(m.bring_up(0) == CpStatus::Done);
    CHECK_EQ(m.cp_model.set_resources(), 0);
    CHECK(m.cp.unmap_compute() == CpStatus::Done);
    CHECK(m.cp_model.unmapped().empty());
  }
}

void test_ring_limits() {
  Machine m(Chip::Polaris10);
  CHECK(m.cp.assign(1) == CpStatus::Done);
  CHECK(m.allocate(4096));   // a 1024-dword graphics ring
  CHECK(m.cp.start(m.start_config()) == CpStatus::TooLong);   // the start stream does not fit
  // Directly: the graphics ring alone.
  Machine n(Chip::Polaris10);
  AmdPolarisCpRingMemory small;
  CHECK(small.allocate(n.arena, n.gart, false, 4096) == VmResult::Done);
  CHECK(n.cp.program_graphics(small.config(), n.gfx) == CpStatus::Done);
  AmdPolarisCpRing& ring = n.cp.graphics();
  // 1100 dwords pad to 1280: more than the ring.
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, 1100); }) == CpStatus::TooLong);
  // More than the staging area: the writer overflows.
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, kCpStagingDwords + 1); }) == CpStatus::BuildFailed);
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) {
          (void)w.room(kCpStagingDwords + 1);   // the writer failed, the builder says nothing
          return true;
        }) == CpStatus::BuildFailed);
  // The fence does not fit after a full staging area.
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, kCpStagingDwords - 4); }, true) == CpStatus::TooLong);
  CHECK(ring.submit([](AmdPolarisCommandWriter&, uint64_t) { return false; }) == CpStatus::BuildFailed);
  CHECK_EQ(ring.write_pointer(), 0);
  // The builder sees the ring position it starts at.
  uint64_t seen = 99;
  CHECK(ring.submit([&](AmdPolarisCommandWriter& w, uint64_t position) {
          seen = position;
          return pm4_nop(w, 2);
        }) == CpStatus::Done);
  CHECK_EQ(seen, 0);
  CHECK_EQ(ring.write_pointer(), 256);
  CHECK_EQ(ring.read_pointer(), 256);
  // A stalled CP: three 256-dword submissions fit (1023 free), the fourth waits and fails.
  n.cp_model.stalled = true;
  for (uint32_t i = 0; i < 3; ++i) CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, 2); }) == CpStatus::Done);
  CHECK_EQ(ring.free_dwords(), 255);
  const uint64_t before = n.time.now_us();
  CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, 2); }) == CpStatus::RingFull);
  CHECK(n.time.now_us() - before >= kUsecTimeout);
  // The CP catches up: the wrap-around runs.
  n.cp_model.stalled = false;
  n.doorbells.write32(doorbell_offset(0x20), ring.write_pointer());
  CHECK_EQ(ring.read_pointer(), ring.write_pointer());
  for (uint32_t i = 0; i < 6; ++i) {
    uint32_t seq = 0;
    CHECK(ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, 2); }, true, &seq) == CpStatus::Done);
    CHECK(ring.fence_signaled(seq));
  }
  CHECK_EQ(n.cp_model.unknown_packets(), 0);
  // Lost fences: the IB test and wait_fence time out.
  AmdPolarisGartBuffer ib;
  CHECK(ib.allocate(n.arena, n.gart, 4096) == VmResult::Done);
  n.cp_model.drop_fences = true;
  CHECK(ring.ib_test(ib.view(), ib.gpu_address(), 1000) == CpStatus::Timeout);
  uint32_t seq = 0;
  CHECK(ring.submit([](AmdPolarisCommandWriter&, uint64_t) { return true; }, true, &seq) == CpStatus::Done);
  CHECK(!ring.fence_signaled(seq));
  CHECK(!ring.wait_fence(seq, 500));
  ib.release();
}

void test_stop_failures() {
  {
    Machine m(Chip::Polaris10);
    CHECK(m.bring_up() == CpStatus::Done);
    m.gpu.poke(reg::kGrbmStatus2, 0x9);   // the RLC never idle
    CHECK(m.cp.stop(m.gfx, false) == CpStatus::Timeout);
    // Every step ran all the same.
    CHECK_EQ(m.gpu.peek(reg::kCpMecCntl), (1u << 28) | (1u << 30));
    CHECK_EQ(m.gpu.peek(reg::kRlcCntl) & 1, 0);
    CHECK_EQ(m.cp_model.unmapped().size(), 8);
  }
  {
    Machine m(Chip::Polaris10);
    CHECK(m.bring_up() == CpStatus::Done);
    m.gpu.poke(reg::kGrbmStatus, 1u << 31);   // GUI_ACTIVE
    CHECK(m.cp.stop(m.gfx, false) == CpStatus::Timeout);
  }
  {
    Machine m(Chip::Polaris10);
    CHECK(m.bring_up() == CpStatus::Done);
    m.gpu.cu_busy_stuck = true;   // the SERDES
    CHECK(m.cp.stop(m.gfx, false) == CpStatus::Timeout);
    CHECK_EQ(m.gpu.peek(reg::kCpMecCntl), (1u << 28) | (1u << 30));
  }
  {
    // The KIQ lost: the unmapping's ring test fails first; stop goes on.
    Machine m(Chip::Polaris10);
    CHECK(m.bring_up() == CpStatus::Done);
    m.cp_model.ignore_scratch = true;
    CHECK(m.cp.stop(m.gfx, false) == CpStatus::Timeout);
    CHECK_EQ(m.gpu.peek(reg::kRlcCntl) & 1, 0);
  }
  {
    // Not started: nothing to unmap, the rest runs.
    Machine m(Chip::Polaris10);
    CHECK(m.cp.stop(m.gfx, false) == CpStatus::Done);
    CHECK_EQ(m.gpu.peek(reg::kCpMecCntl), (1u << 28) | (1u << 30));
  }
}

void test_restart_kiq() {
  Machine m(Chip::Polaris10);
  CHECK(m.bring_up() == CpStatus::Done);
  // Some KIQ work, then the reset: the queue is gone and its registers cleared.
  CHECK(m.cp.kiq().ring_test() == CpStatus::Done);
  const CpQueueId k = m.cp.queues().kiq;
  const uint32_t srbm = k.pipe | k.me << 2 | k.queue << 8;
  {
    AmdPolarisAccess::SrbmSelection selection(m.access, k.me, k.pipe, k.queue, 0);
    CHECK(mqd_deactivate(m.access, kDequeueResetWaves));
  }
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, srbm), 0);
  m.cp.kiq().set_running(false);
  m.gpu.clear_log();
  CHECK(m.cp.restart_kiq() == CpStatus::Done);
  CHECK_EQ(m.gpu.writes_to(reg::kRlcCpSchedulers).size(), 2);
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, srbm), 1);
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdPqWptr, srbm), 0);
  CHECK_EQ(m.cp.kiq().write_pointer(), 0);
  CHECK_EQ(load_shared_dword(m.kiq_memory.config().ring, 0), 0);
  CHECK_EQ(load_shared_dword(m.kiq_memory.config().mqd, 0), kMqdHeader);
  CHECK(m.cp.kiq().ring_test() == CpStatus::Done);
  CHECK(m.cp.unmap_compute() == CpStatus::Done);
}

void test_interrupts() {
  Machine m(Chip::Polaris10);
  CHECK(m.bring_up() == CpStatus::Done);
  AmdPolarisIhSources sources;
  CHECK(m.cp.attach_interrupts(sources));
  CHECK(!m.cp.attach_interrupts(sources));   // already there: rolled back to the first set
  IhEntry e;
  e.source = reg::kSrcCpEndOfPipe;
  e.ring = 0;
  const uint64_t gfx_eops = m.cp.graphics().end_of_pipe_interrupts();
  sources.dispatch(e);
  CHECK_EQ(m.cp.graphics().end_of_pipe_interrupts(), gfx_eops + 1);
  const CpQueueId c5 = m.cp.queues().compute[5];
  e.ring = c5.pipe | c5.me << 2 | c5.queue << 4;
  CHECK(m.cp.ring_of(e.ring) == &m.cp.compute(5));
  const uint64_t c5_eops = m.cp.compute(5).end_of_pipe_interrupts();
  sources.dispatch(e);
  CHECK_EQ(m.cp.compute(5).end_of_pipe_interrupts(), c5_eops + 1);
  const CpQueueId k = m.cp.queues().kiq;
  CHECK(m.cp.ring_of(k.pipe | k.me << 2 | k.queue << 4) == &m.cp.kiq());
  CHECK(m.cp.ring_of(1) == nullptr);                     // ME 0 pipe 1
  CHECK(m.cp.ring_of(3u | 1u << 2 | 7u << 4) == nullptr);   // MEC1 pipe 3 queue 7: unused
  e.ring = 0x77;
  sources.dispatch(e);   // no such ring: ignored
  e.source = reg::kSrcCpPrivRegFault;
  e.ring = 0;
  sources.dispatch(e);
  e.source = reg::kSrcCpPrivInstrFault;
  e.ring = 0x15;
  sources.dispatch(e);
  CHECK_EQ(m.cp.privileged_faults(), 2);
  CHECK_EQ(m.cp.last_fault_ring(), 0x15);
  CHECK_EQ(sources.unhandled(), 0);
  m.cp.detach_interrupts(sources);
  sources.dispatch(e);
  CHECK_EQ(sources.unhandled(), 1);
  // Rollback when a later source is taken.
  AmdPolarisIhSources busy;
  IhHandler other{[](void*, const IhEntry&) {}, nullptr};
  CHECK(busy.add(reg::kSrcCpPrivInstrFault, &other));
  CHECK(!m.cp.attach_interrupts(busy));
  CHECK(busy.add(reg::kSrcCpEndOfPipe, &other));
  CHECK(busy.add(reg::kSrcCpPrivRegFault, &other));
  AmdPolarisIhSources busy2;
  CHECK(busy2.add(reg::kSrcCpPrivRegFault, &other));
  CHECK(!m.cp.attach_interrupts(busy2));
  CHECK(busy2.add(reg::kSrcCpEndOfPipe, &other));
  // The enables of 14.3.
  m.gpu.clear_log();
  m.cp.set_end_of_pipe_interrupts(true);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & (1u << 26), 1u << 26);
  for (uint32_t pipe = 0; pipe < 4; ++pipe) CHECK_EQ(m.gpu.peek(compute_pipe_int_cntl(1, pipe)) & (1u << 26), 1u << 26);
  for (uint32_t pipe = 0; pipe < 4; ++pipe) CHECK_EQ(m.gpu.writes_to(compute_pipe_int_cntl(2, pipe)).size(), 0);
  m.cp.set_end_of_pipe_interrupts(false);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & (1u << 26), 0);
  m.cp.set_fault_interrupts(true);
  CHECK_EQ(m.gpu.peek(reg::kCpIntCntlRing0) & ((1u << 22) | (1u << 23) | (1u << 14)), (1u << 22) | (1u << 23) | (1u << 14));
  CHECK_EQ(m.gpu.peek(reg::kSqInterruptMsgCtrl) & 1, 0);
}

void test_threads() {
  Machine m(Chip::Polaris10);
  CHECK(m.bring_up(2) == CpStatus::Done);
  constexpr uint32_t kThreads = 4, kEach = 40;
  std::atomic<uint32_t> failures{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      AmdPolarisCpRing& ring = t % 2 ? m.cp.compute(t / 2) : m.cp.graphics();
      for (uint32_t i = 0; i < kEach; ++i) {
        uint32_t seq = 0;
        if (ring.submit([](AmdPolarisCommandWriter& w, uint64_t) { return pm4_nop(w, 8); }, true, &seq) != CpStatus::Done) {
          ++failures;
          continue;
        }
        if (!ring.wait_fence(seq)) ++failures;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK_EQ(failures.load(), 0);
  CHECK_EQ(m.cp.graphics().last_sequence(), 2 * kEach);
  CHECK(m.cp.graphics().fence_signaled(2 * kEach));
  CHECK_EQ(m.cp.compute(0).last_sequence(), kEach);
  CHECK_EQ(m.cp.compute(1).last_sequence(), kEach);
  CHECK_EQ(m.cp_model.unknown_packets(), 0);
}

}  // namespace

int main() {
  test_status_names();
  test_assignment();
  test_ring_config();
  test_ring_memory();
  test_mqd_init();
  test_mqd_commit();
  test_mqd_deactivate();
  test_program_graphics();
  for (const Chip chip : {Chip::Polaris10, Chip::Polaris11, Chip::Tonga, Chip::Topaz, Chip::Carrizo, Chip::Stoney, Chip::Fiji}) test_start(chip);
  test_start_failures();
  test_ring_limits();
  test_stop_failures();
  test_restart_kiq();
  test_interrupts();
  test_threads();
  if (g_failed.load() != 0) {
    printf("AmdPolarisCpTest: %d failure(s)\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisCpTest: all passed\n");
  return 0;
}
