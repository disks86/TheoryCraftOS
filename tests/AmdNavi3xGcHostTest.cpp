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

// Host test of the GC init host (Navi3x.md 7.3 steps 8 and 14.5 to 14.7, 7.5 steps 1 to 4, 10.3, 10.4, 10.6): the MES KIQ start (MES pipes,
// the KIQ pipe's HQD from its MQD, the scheduler entry) and stop, the legacy KIQ on ME 1 and its dequeue, the kernel ring MQDs built from
// AmdCore rings and mapped through the KIQ ring (the GC 11 CP model of tests/FakeAmdNavi3xCp.hpp), the ring tests with a hung ring among
// healthy ones, unmapping in reverse order, every refusal and failure path; then the whole GC init of 7.3 (PSP load, RS64, Navi 31) run
// end to end through AmdNavi3xGcInit / AmdNavi3xGcSteps with this host, its failure at the ring tests undone, suspend and resume.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeAmdNavi3xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcHost.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;
namespace hub = hardware::amd_navi3x::reg::hub;
using amd_core::FirmwareLoadMethod;
using amd_core::MesQueueType;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;
constexpr uint64_t kWbGpu = 0x0000800000100000ull;
constexpr uint64_t kKiqRingGpu = 0x0000800000200000ull;
constexpr uint64_t kRingGpu0 = 0x0000800000300000ull;   // kernel ring i at + i * 0x10000
constexpr uint64_t kIbGpu = 0x0000800000400000ull;
constexpr uint64_t kMqdGpu0 = 0x0000800000500000ull;    // KIQ MQD; ring i's at + (i + 1) * 0x1000
constexpr uint64_t kEopGpu0 = 0x0000800000600000ull;    // KIQ EOP; ring i's at + (i + 1) * 0x1000
constexpr reg::GcHeader kHeader = reg::GcHeader::Gc1100;

template <class R> uint64_t at() { return reg::gc_byte(R::at(kHeader)); }
uint32_t field(uint32_t value, uint32_t low, uint32_t bits) { return (value >> low) & ((1u << bits) - 1); }
uint32_t grbm(uint32_t me, uint32_t pipe, uint32_t queue) { return pipe | me << 2 | queue << 8; }

struct Smu final : ISmuFirmwareStart {
  int calls = 0;
  bool ok = true;
  bool load_smu_firmware() override {
    ++calls;
    return ok;
  }
};

// One CP queue: its ring, its CP model, its MQD memory.
struct Engine {
  explicit Engine(uint32_t ring_words = 2048) : words(ring_words, 0) {}   // room for the 11.2 clear state on gfx ring 0
  std::vector<uint32_t> words;
  std::vector<uint32_t> ib = std::vector<uint32_t>(64, 0);
  std::vector<uint32_t> mqd = std::vector<uint32_t>(mqd::compute::kDwords, 0xFFFFFFFFu);
  std::unique_ptr<amd_core::AmdCoreRing> ring;
  std::unique_ptr<FakeAmdNavi3xCp> cp;
};

struct HostRig {
  RegisterModel mmio{"gc", kBarBytes};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  AmdNavi3xGc g{mmio, kHeader};
  const ChipInfo& chip = chip_info(Chip::kNavi31);
  KernelQueueTopology topology;
  Engine kiq_engine;
  std::unique_ptr<amd_core::AmdCoreFences> fences;
  std::unique_ptr<amd_core::AmdCoreKiq> kiq;
  std::vector<std::unique_ptr<Engine>> engines;
  std::vector<GcHostRing> rings;
  Smu smu;
  GcHostConfig config;

  static amd_core::RingConfig ring_config(amd_core::RingType type, uint32_t index) {
    amd_core::RingConfig c;
    c.type = type;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = doorbell::slot(index);
    c.doorbell_64 = true;
    return c;
  }
  void make_engine(Engine& e, amd_core::RingType type, uint32_t index, uint64_t ring_gpu) {
    e.ring = std::make_unique<amd_core::AmdCoreRing>(ring_config(type, index), ArrayView<uint32_t>(e.words.data(), e.words.size()), ring_gpu,
                                                     wb, core, &doorbells);
    e.cp = std::make_unique<FakeAmdNavi3xCp>(mmio, doorbells, doorbell::slot(index), ArrayView<uint32_t>(e.words.data(), e.words.size()),
                                             wb_words, kWbGpu, e.ib, kIbGpu);
  }

  explicit HostRig(bool mes_kiq = true, uint32_t compute_rings = 2, uint32_t gfx0_words = 2048) {
    topology = kernel_queue_topology(chip, {false, false, compute_rings}).value();
    make_engine(kiq_engine, amd_core::RingType::kKiq, mes_kiq ? doorbell::kMesKiq : doorbell::kKiq, kKiqRingGpu);
    CHECK(kiq_engine.ring->init() == amd_core::RingError::kNone);
    kiq_engine.cp->set_rptr_slot(kiq_engine.ring->rptr_slot());
    fences = std::make_unique<amd_core::AmdCoreFences>(wb, kiq_engine.ring->fence_slot(),
                                                       amd_core::ring_defaults(amd_core::RingType::kKiq).hw_submissions, time);
    kiq = std::make_unique<amd_core::AmdCoreKiq>(*kiq_engine.ring, *fences, amd_core::CpGeneration::kGfx11, time);
    std::vector<KernelQueueSlot> slots;
    for (uint32_t i = 0; i < topology.gfx_rings; ++i) slots.push_back(topology.gfx[i]);
    for (uint32_t i = 0; i < topology.compute_rings; ++i) slots.push_back(topology.compute[i]);
    for (size_t i = 0; i < slots.size(); ++i) {
      engines.push_back(std::make_unique<Engine>(i == 0 ? gfx0_words : 2048));
      Engine& e = *engines.back();
      const bool gfx = slots[i].type == MesQueueType::kGfx;
      make_engine(e, gfx ? amd_core::RingType::kGfx : amd_core::RingType::kCompute, slots[i].doorbell_index, kRingGpu0 + 0x10000ull * i);
      GcHostRing r;
      r.ring = e.ring.get();
      r.slot = slots[i];
      r.mqd = ArrayView<uint32_t>(e.mqd.data(), e.mqd.size());
      r.mqd_gpu = kMqdGpu0 + 0x1000ull * (i + 1);
      r.eop_gpu = gfx ? 0 : kEopGpu0 + 0x1000ull * (i + 1);
      rings.push_back(r);
    }
    config.chip = &chip;
    config.mes_kiq = mes_kiq;
    config.kiq.ring = kiq_engine.ring.get();
    config.kiq.kiq = kiq.get();
    config.kiq.mqd = ArrayView<uint32_t>(kiq_engine.mqd.data(), kiq_engine.mqd.size());
    config.kiq.mqd_gpu = kMqdGpu0;
    config.kiq.eop_gpu = kEopGpu0;
    config.kiq.scheduler.start_address = 0x0000000000100000ull;
    config.kiq.kiq_pipe.start_address = 0x0000000000140000ull;
    config.kiq.legacy_pipe = 1;
    config.kiq.legacy_queue = 3;
    config.rings = ArrayView<const GcHostRing>(rings.data(), rings.size());
    config.cleaner_shader_gpu = 0;
    config.ring_test_timeout_us = 200;
    config.smu = &smu;
    // The legacy KIQ teardown: a dequeue request finishes at once (CP_HQD_ACTIVE back to 0).
    mmio.define(at<gc::CpHqdDequeueRequest>()).on_write([this](uint64_t v) {
      if (v != 0) mmio.poke(at<gc::CpHqdActive>(), 0);
    });
  }
  // The KIQ's packets of one opcode.
  std::vector<std::vector<uint32_t>> kiq_packets(uint32_t opcode) const { return kiq_engine.cp->packets_of(opcode); }
};

void test_mes_kiq() {
  HostRig rig;
  AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
  CHECK(host.start_kiq() && host.status() == GcHostStatus::kOk && host.kiq_running());
  using C = gc::CpMesCntl;
  // 7.5 step 2: the resets, each pipe's program counter (start >> 2) with (ME 3, pipe) selected, then both pipes active.
  const std::vector<uint64_t> cntl = rig.mmio.writes_to(at<C>());
  CHECK(!cntl.empty() && cntl.back() == (1u << 26 | 1u << 27));
  CHECK(rig.mmio.wrote_in_order({{at<gc::GrbmGfxCntl>(), grbm(3, 0, 0)}, {at<gc::CpMesPrgrmCntrStart>(), 0x00100000 >> 2},
                                 {at<gc::GrbmGfxCntl>(), grbm(3, 1, 0)}, {at<gc::CpMesPrgrmCntrStart>(), 0x00140000 >> 2}}));
  // 7.5 step 3: the KIQ pipe's own queue: (ME 3, pipe 1, queue 0), its MQD's ring and doorbell 0x00C, ACTIVE last, then select 0.
  const auto& mqd = rig.kiq_engine.mqd;
  CHECK(mqd[mqd::compute::kCpHqdPqBaseLo] == static_cast<uint32_t>(kKiqRingGpu >> 8));
  CHECK(field(mqd[mqd::compute::kCpHqdPqDoorbellControl], 2, 26) == doorbell::slot(doorbell::kMesKiq));
  CHECK(mqd[mqd::compute::kCpHqdPqRptrReportAddrLo] == static_cast<uint32_t>(rig.kiq_engine.ring->slot_address(rig.kiq_engine.ring->rptr_slot())));
  CHECK(mqd[mqd::compute::kCpHqdPqWptrPollAddrLo] == static_cast<uint32_t>(rig.kiq_engine.ring->slot_address(rig.kiq_engine.ring->wptr_slot())));
  CHECK(rig.mmio.wrote_in_order({{at<gc::GrbmGfxCntl>(), grbm(3, 1, 0)}, {at<gc::CpMqdBaseAddr>(), static_cast<uint32_t>(kMqdGpu0)},
                                 {at<gc::CpHqdPqBase>(), static_cast<uint32_t>(kKiqRingGpu >> 8)}, {at<gc::CpHqdActive>(), 1},
                                 {at<gc::GrbmGfxCntl>(), 0}}));
  // 7.5 step 4: scheduler1 = 0x80 | 3 << 5 | 1 << 3 | 0.
  CHECK(rig.mmio.peek(at<gc::RlcCpSchedulers>()) == 0xE800);
  CHECK(rig.mmio.violations().empty() && !rig.g.faulted());
  // A second start is refused; the KIQ stays as it is.
  const uint64_t writes = rig.mmio.write_count();
  CHECK(!host.start_kiq() && host.status() == GcHostStatus::kBadConfig && rig.mmio.write_count() == writes);
  // Stop: both pipes halted with the icache invalidated, the scheduler entry cleared, the ring not ready.
  host.stop_kiq();
  const uint32_t stopped = static_cast<uint32_t>(rig.mmio.peek(at<C>()));
  CHECK((stopped & (1u << 26 | 1u << 27)) == 0 && (stopped & (1u << 30)) && (stopped & (1u << 4)) && (stopped & (3u << 16)) == (3u << 16));
  CHECK(rig.mmio.peek(at<gc::RlcCpSchedulers>()) == 0 && !rig.kiq_engine.ring->ready() && !host.kiq_running());
  // A second stop does nothing.
  const uint64_t after = rig.mmio.write_count();
  host.stop_kiq();
  CHECK(rig.mmio.write_count() == after);
  // Start again (resume): the same sequence.
  CHECK(host.start_kiq() && rig.mmio.peek(at<gc::RlcCpSchedulers>()) == 0xE800);

  // The direct load of 7.5 step 1: the MES images through registers, then the enable.
  HostRig direct;
  MesDirectImages images;
  images.code[0] = 0x0000800001000000ull, images.code[1] = 0x0000800001100000ull;
  images.data[0] = 0x0000800001200000ull, images.data[1] = 0x0000800001300000ull;
  direct.config.kiq.direct = &images;
  AmdNavi3xGcHost dhost(direct.g, direct.time, direct.config);
  CHECK(dhost.start_kiq());
  CHECK(!direct.mmio.writes_to(at<gc::CpMesIcBaseLo>()).empty() && direct.mmio.peek(at<gc::RlcCpSchedulers>()) == 0xE800);
  CHECK(direct.mmio.peek(at<C>()) == (1u << 26 | 1u << 27));
}

void test_legacy_kiq() {
  HostRig rig(false);
  AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
  CHECK(host.start_kiq());
  // ME 1, pipe 1, queue 3; a kernel compute MQD (no MES pipe), doorbell 0x000; scheduler0 = 0x80 | 1 << 5 | 1 << 3 | 3.
  CHECK(rig.mmio.writes_to(at<gc::CpMesCntl>()).empty());
  CHECK(rig.mmio.wrote_in_order({{at<gc::GrbmGfxCntl>(), grbm(1, 1, 3)}, {at<gc::CpHqdActive>(), 1}, {at<gc::GrbmGfxCntl>(), 0}}));
  CHECK(field(rig.kiq_engine.mqd[mqd::compute::kCpHqdPqDoorbellControl], 2, 26) == 0);
  CHECK(rig.mmio.peek(at<gc::RlcCpSchedulers>()) == 0xAB);
  // Stop: the 15.4 compute-queue path on that HQD (DEQUEUE_REQUEST 2, SPI reset), polled idle, scheduler0 cleared.
  rig.mmio.clear_log();
  host.stop_kiq();
  CHECK(rig.mmio.wrote_in_order({{at<gc::GrbmGfxCntl>(), grbm(1, 1, 3)}, {at<gc::CpHqdDequeueRequest>(), 2}, {at<gc::GrbmGfxCntl>(), 0}}));
  CHECK(!rig.mmio.writes_to(at<gc::SpiComputeQueueReset>()).empty());
  CHECK(rig.mmio.peek(at<gc::RlcCpSchedulers>()) == 0 && rig.mmio.peek(at<gc::CpHqdActive>()) == 0 && !host.kiq_running());

  // Refusals before anything is written: the legacy KIQ on a kernel compute ring's HQD (ME 1, pipe 0, queue 0), a pipe or queue the
  // chip lacks, the MES KIQ doorbell on a legacy KIQ.
  auto refused = [](void (*change)(HostRig&)) {
    HostRig r(false);
    change(r);
    AmdNavi3xGcHost h(r.g, r.time, r.config);
    const bool refused_ok = !h.start_kiq() && h.status() == GcHostStatus::kBadConfig && r.mmio.write_count() == 0;
    return refused_ok;
  };
  CHECK(refused([](HostRig& r) { r.config.kiq.legacy_pipe = 0, r.config.kiq.legacy_queue = 0; }));
  CHECK(refused([](HostRig& r) { r.config.kiq.legacy_pipe = 4; }));
  CHECK(refused([](HostRig& r) { r.config.kiq.legacy_queue = 4; }));
  CHECK(refused([](HostRig& r) { r.config.mes_kiq = true; }));   // the ring rings doorbell 0x000, not 0x00C
}

void test_map_and_rings() {
  HostRig rig;
  AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
  // Nothing maps or tests before the KIQ runs.
  CHECK(!host.map_kernel_queues() && host.status() == GcHostStatus::kBadConfig);
  CHECK(!host.test_rings() && host.status() == GcHostStatus::kBadConfig);
  CHECK(host.start_kiq());
  CHECK(host.map_kernel_queues() && host.mapped() == rig.rings.size());
  // SET_RESOURCES with the compute queue mask (2 rings: pipe 0 queue 0, pipe 1 queue 0), then one MAP_QUEUES per ring, in ring order.
  const auto sr = rig.kiq_packets(0xA0);
  CHECK(sr.size() == 1 && sr[0][2] == 0x11);
  const auto mq = rig.kiq_packets(0xA2);
  CHECK(mq.size() == rig.rings.size());
  for (size_t i = 0; i < mq.size() && i < rig.rings.size(); ++i) {
    const GcHostRing& r = rig.rings[i];
    const bool gfx = r.slot.type == MesQueueType::kGfx;
    CHECK(field(mq[i][1], 18, 3) == (gfx ? 0u : 1u) && field(mq[i][1], 26, 3) == (gfx ? 4u : 0u));
    CHECK(mq[i][2] == doorbell::slot(r.slot.doorbell_index) << 2 && mq[i][3] == static_cast<uint32_t>(r.mqd_gpu));
    CHECK(mq[i][5] == static_cast<uint32_t>(r.ring->slot_address(r.ring->wptr_slot())));
    // Each MQD was built from its ring: base, doorbell.
    const auto& m = rig.engines[i]->mqd;
    if (gfx) {
      CHECK(m[mqd::gfx::kCpGfxHqdBase] == static_cast<uint32_t>((kRingGpu0 + 0x10000ull * i) >> 8));
      CHECK(field(m[mqd::gfx::kCpRbDoorbellControl], 2, 26) == doorbell::slot(r.slot.doorbell_index));
    } else {
      CHECK(m[mqd::compute::kCpHqdPqBaseLo] == static_cast<uint32_t>((kRingGpu0 + 0x10000ull * i) >> 8));
      CHECK(m[mqd::compute::kCpHqdEopBaseAddrLo] == static_cast<uint32_t>(r.eop_gpu >> 8));
    }
  }
  // The high-priority rings (gfx pipe 1, compute ring 0) carry their priority.
  CHECK(rig.engines[1]->mqd[mqd::gfx::kCpGfxHqdQueuePriority] != 0);
  CHECK(rig.engines[2]->mqd[mqd::compute::kCpHqdPipePriority] == 2 && rig.engines[2]->mqd[mqd::compute::kCpHqdQueuePriority] == 15);
  // 11.2: gfx ring 0 started with CP_MAX_CONTEXT 7, CP_DEVICE_ID 1 and the whole clear-state buffer (PREAMBLE begin, CONTEXT_CONTROL,
  // the SET_CONTEXT_REG runs, PREAMBLE end, CLEAR_STATE); gfx ring 1 with CLEAR_STATE 0 only; the compute rings with nothing.
  CHECK(rig.mmio.peek(at<gc::CpMaxContext>()) == 7 && rig.mmio.peek(at<gc::CpDeviceId>()) == 1);
  const auto pre = rig.engines[0]->cp->packets_of(0x4A);
  CHECK(pre.size() == 2 && pre[0].size() == 2 && pre[0][1] == kPreambleBeginClearState && pre[1][1] == kPreambleEndClearState);
  CHECK(rig.engines[0]->cp->packets_of(0x28).size() == 1 && rig.engines[0]->cp->packets_of(0x12).size() == 1);
  CHECK(!rig.engines[0]->cp->packets_of(0x69).empty());
  const auto cs1 = rig.engines[1]->cp->packets_of(0x12);
  CHECK(cs1.size() == 1 && cs1[0].size() == 2 && cs1[0][1] == 0 && rig.engines[1]->cp->packets_of(0x4A).empty());
  CHECK(rig.engines[2]->cp->packets_of(0x12).empty() && rig.engines[0]->cp->bad == 0 && rig.engines[1]->cp->bad == 0);
  // A second map is refused.
  CHECK(!host.map_kernel_queues() && host.status() == GcHostStatus::kBadConfig);

  // 14.7: the KIQ and every kernel ring pass the register ring test.
  CHECK(host.test_rings() && host.failed_ring() == 0xFFFFFFFFu);
  CHECK(rig.kiq_packets(0x79).size() == 1);
  for (const auto& e : rig.engines) CHECK(e->cp->packets_of(0x79).size() == 1 && e->ring->ready());

  // A hung ring among healthy ones: every ring is still tested, the hung one is reported and marked not ready.
  rig.engines[2]->cp->stalled = true;
  CHECK(!host.test_rings() && host.status() == GcHostStatus::kRingTest && host.failed_ring() == 3 &&
        host.submit_status() == SubmitStatus::kTimeout);
  CHECK(!rig.engines[2]->ring->ready() && rig.engines[3]->cp->packets_of(0x79).size() == 2 && rig.engines[3]->ring->ready());
  rig.engines[2]->cp->stalled = false;

  // Unmap: UNMAP_QUEUES (preempt) for each ring in reverse order; the rings are not ready.
  host.unmap_kernel_queues();
  const auto uq = rig.kiq_packets(0xA3);
  CHECK(uq.size() == rig.rings.size());
  for (size_t i = 0; i < uq.size(); ++i) {
    const GcHostRing& r = rig.rings[rig.rings.size() - 1 - i];
    CHECK(field(uq[i][1], 0, 2) == 0 && uq[i][2] == doorbell::slot(r.slot.doorbell_index) << 2);
  }
  for (const auto& e : rig.engines) CHECK(!e->ring->ready());
  CHECK(host.mapped() == 0);
  host.unmap_kernel_queues();   // nothing mapped: nothing sent
  CHECK(rig.kiq_packets(0xA3).size() == rig.rings.size());
  CHECK(rig.kiq_engine.cp->bad == 0);
  // A hung KIQ (mapped again first): reported as ring 0, and the KIQ ring is marked not ready.
  CHECK(host.map_kernel_queues());
  rig.kiq_engine.cp->stalled = true;
  CHECK(!host.test_rings() && host.failed_ring() == 0 && !rig.kiq_engine.ring->ready());
}

// 15.4 per-queue reset of a kernel ring (MMIO path) and the ring programmed again: the queue reset, the pipe reset when it fails (with the
// other rings of the pipe preempted and mapped again), the MQD, one MAP_QUEUES without SET_RESOURCES, the clear state, the ring test.
void install_queue_model(HostRig& rig) {
  rig.mmio.define(at<gc::RlcSafeMode>()).self_clearing(1);
  // MAP_QUEUES loads the queue from its fresh MQD: the engine reads from ring word 0 again.
  rig.kiq_engine.cp->on_packet = [&rig](const std::vector<uint32_t>& p) {
    if (p.size() < 3 || ((p[0] >> 8) & 0xFF) != 0xA2) return;
    for (auto& e : rig.engines)
      if (e->ring->config().doorbell_slot << 2 == p[2]) e->cp->restart();
  };
}

void test_reset_ring() {
  HostRig rig;
  install_queue_model(rig);
  AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
  uint32_t affected = 0xFFFF;
  CHECK(!host.reset_ring(0, &affected) && host.status() == GcHostStatus::kBadConfig && affected == 0);   // nothing mapped
  CHECK(host.start_kiq() && host.map_kernel_queues() && host.test_rings());
  const size_t maps = rig.kiq_packets(0xA2).size(), resources = rig.kiq_packets(0xA0).size();
  const size_t preambles = rig.engines[0]->cp->packets_of(0x4A).size();
  // Gfx ring 0 (pipe 0, queue 0): CP_VMID_RESET = VMID 0 | PIPE0_QUEUES bit 0 inside safe mode and the CP mutex.
  rig.mmio.clear_log();
  CHECK(host.reset_ring(0, &affected) && affected == 1u && rig.engines[0]->ring->ready());
  const std::vector<uint64_t> vmid = rig.mmio.writes_to(at<gc::CpVmidReset>());
  CHECK(vmid.size() == 1 && vmid[0] == (1u | 1u << 16));
  CHECK(rig.mmio.wrote_in_order({{at<gc::RlcSafeMode>(), 0x3}, {at<gc::CpGfxIndexMutex>(), 0x9}, {at<gc::CpVmidReset>(), 1u | 1u << 16},
                                 {at<gc::CpGfxIndexMutex>(), 0x8}, {at<gc::RlcSafeMode>(), 0x1}}));
  // One MAP_QUEUES for that ring (its doorbell, its MQD), no SET_RESOURCES; the clear state again; the ring test passed.
  const auto mq = rig.kiq_packets(0xA2);
  CHECK(mq.size() == maps + 1 && mq.back()[2] == doorbell::slot(rig.rings[0].slot.doorbell_index) << 2 &&
        mq.back()[3] == static_cast<uint32_t>(rig.rings[0].mqd_gpu) && rig.kiq_packets(0xA0).size() == resources);
  CHECK(rig.engines[0]->cp->packets_of(0x4A).size() == preambles + 2 && rig.engines[0]->cp->packets_of(0x79).size() == 2);
  CHECK(rig.engines[0]->ring->write_pointer() != 0 && rig.engines[0]->cp->bad == 0);
  // Gfx ring 1 (pipe 1) gets CLEAR_STATE only, its PIPE1_QUEUES bit (24).
  CHECK(host.reset_ring(1, &affected) && affected == 2u && rig.mmio.writes_to(at<gc::CpVmidReset>()).back() == (1u | 1u << 24));
  CHECK(rig.engines[1]->cp->packets_of(0x12).size() == 2 && rig.engines[1]->cp->packets_of(0x4A).empty());
  // Compute ring 2 (pipe 0 queue 0): the dequeue and SPI_COMPUTE_QUEUE_RESET with the queue selected.
  rig.mmio.clear_log();
  CHECK(host.reset_ring(2, &affected) && affected == 4u);
  CHECK(rig.mmio.wrote_in_order({{at<gc::GrbmGfxCntl>(), grbm(1, rig.rings[2].slot.pipe, rig.rings[2].slot.queue)},
                                 {at<gc::CpHqdDequeueRequest>(), 2}, {at<gc::SpiComputeQueueReset>(), 1}, {at<gc::GrbmGfxCntl>(), 0}}));
  CHECK(rig.engines[2]->cp->packets_of(0x12).empty() && rig.engines[2]->ring->ready());
  CHECK(!host.reset_ring(4, &affected) && host.status() == GcHostStatus::kBadConfig);

  // A gfx queue that stays active: the queue reset times out, the pipe reset (PFP / ME pipe 0 reset set then cleared) brings it back.
  rig.mmio.poke(at<gc::CpGfxHqdActive>(), 1);
  rig.mmio.define(at<gc::CpMeCntl>()).on_write([&rig](uint64_t v) {
    if (v & (1u << 18 | 1u << 20)) rig.mmio.poke(at<gc::CpGfxHqdActive>(), 0);
  });
  rig.mmio.define(at<gc::CpVmidReset>()).self_clearing(~uint64_t{0});
  CHECK(host.reset_ring(0, &affected) && affected == 1u && rig.engines[0]->ring->ready());
  const std::vector<uint64_t> me = rig.mmio.writes_to(at<gc::CpMeCntl>());
  CHECK(me.size() >= 2 && (me[me.size() - 2] & (1u << 18 | 1u << 20)) == (1u << 18 | 1u << 20) && (me.back() & (1u << 18 | 1u << 20)) == 0);
  // Both resets fail: kReset, the ring stays not ready, nothing is mapped.
  rig.mmio.define(at<gc::CpMeCntl>()).on_write([](uint64_t) {});
  rig.mmio.poke(at<gc::CpGfxHqdActive>(), 1);
  const size_t before = rig.kiq_packets(0xA2).size();
  CHECK(!host.reset_ring(0, &affected) && host.status() == GcHostStatus::kReset && host.power_status() == PowerStatus::kTimeout &&
        affected == 0 && !rig.engines[0]->ring->ready() && rig.kiq_packets(0xA2).size() == before);
  rig.mmio.poke(at<gc::CpGfxHqdActive>(), 0);
  // A ring whose test fails after the reset: reported, marked not ready.
  rig.engines[1]->cp->stalled = true;
  CHECK(!host.reset_ring(1, &affected) && host.status() == GcHostStatus::kRingTest && affected == 2u && !rig.engines[1]->ring->ready());
  rig.engines[1]->cp->stalled = false;
  // A KIQ that does not answer: the MAP_QUEUES fails.
  rig.kiq_engine.cp->stalled = true;
  CHECK(!host.reset_ring(2, &affected) && host.status() == GcHostStatus::kMap && !rig.engines[2]->ring->ready());
  rig.kiq_engine.cp->stalled = false;

  // Eight compute rings, two per pipe: a compute queue that does not dequeue takes the RS64 pipe reset, and the other ring of its pipe is
  // preempted (UNMAP_QUEUES) and mapped again too.
  HostRig wide(true, 8);
  install_queue_model(wide);
  wide.mmio.define(at<gc::CpHqdDequeueRequest>()).on_write([](uint64_t) {});
  AmdNavi3xGcHost h(wide.g, wide.time, wide.config);
  CHECK(h.start_kiq() && h.map_kernel_queues() && h.test_rings());
  uint32_t first = 0xFF, partner = 0xFF;
  for (uint32_t i = 0; i < wide.rings.size(); ++i) {
    if (wide.rings[i].slot.type != MesQueueType::kCompute) continue;
    if (first == 0xFF) {
      first = i;
    } else if (partner == 0xFF && wide.rings[i].slot.pipe == wide.rings[first].slot.pipe) {
      partner = i;
    }
  }
  CHECK(first != 0xFF && partner != 0xFF);
  if (first != 0xFF && partner != 0xFF) {
    wide.mmio.poke(at<gc::CpHqdActive>(), 1);
    const size_t unmaps = wide.kiq_packets(0xA3).size(), wide_maps = wide.kiq_packets(0xA2).size();
    CHECK(h.reset_ring(first, &affected) && affected == (1u << first | 1u << partner));
    CHECK(wide.mmio.writes_to(at<gc::CpMecRs64Cntl>()).size() >= 2 && wide.kiq_packets(0xA3).size() == unmaps + 1 &&
          wide.kiq_packets(0xA2).size() == wide_maps + 2 && wide.engines[first]->ring->ready() && wide.engines[partner]->ring->ready());
  }
  // forget_after_reset: nothing sent, every ring not ready, the KIQ can be started again.
  const uint64_t writes = wide.mmio.write_count();
  const size_t kiq_words = wide.kiq_packets(0xA3).size();
  h.forget_after_reset();
  CHECK(wide.mmio.write_count() == writes && wide.kiq_packets(0xA3).size() == kiq_words && !h.kiq_running() && h.mapped() == 0);
  for (const auto& e : wide.engines) CHECK(!e->ring->ready());
  CHECK(!wide.kiq_engine.ring->ready());
}

void test_failures() {
  {
    // A stalled KIQ: the map times out; every ring is unmapped again (best effort) and none is ready.
    HostRig rig;
    AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
    CHECK(host.start_kiq());
    rig.kiq_engine.cp->stalled = true;
    CHECK(!host.map_kernel_queues() && host.status() == GcHostStatus::kMap && host.queue_status() == QueueStatus::kKiqFailed);
    CHECK(host.mapped() == 0);
    for (const auto& e : rig.engines) CHECK(!e->ring->ready());
  }
  {
    // Gfx ring 0 too small for the clear-state buffer: the step fails and every mapped ring is unmapped again.
    HostRig rig(true, 2, 512);
    AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
    CHECK(host.start_kiq());
    CHECK(!host.map_kernel_queues() && host.status() == GcHostStatus::kClearState && host.submit_status() == SubmitStatus::kNoRoom);
    CHECK(host.mapped() == 0 && rig.kiq_packets(0xA3).size() == rig.rings.size() && rig.engines[0]->cp->packets_of(0x4A).empty());
    for (const auto& e : rig.engines) CHECK(!e->ring->ready());
    CHECK(strcmp(gc_host_status_name(GcHostStatus::kClearState), "clear state not submitted") == 0);
  }
  {
    // A compute ring's EOP buffer that is not 256-byte aligned: the MQD is refused before any packet.
    HostRig rig;
    rig.rings[2].eop_gpu += 0x80;
    AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
    CHECK(host.start_kiq());
    CHECK(!host.map_kernel_queues() && host.status() == GcHostStatus::kMqd && host.mqd_error() != MqdError::None);
    CHECK(rig.kiq_packets(0xA0).empty() && rig.kiq_packets(0xA2).empty() && host.mapped() == 0);
  }
  {
    // The KIQ's own MQD refused (EOP misaligned): nothing written to the MES.
    HostRig rig;
    rig.config.kiq.eop_gpu += 4;
    AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
    CHECK(!host.start_kiq() && host.status() == GcHostStatus::kMqd && rig.mmio.writes_to(at<gc::CpMesCntl>()).empty() && !host.kiq_running());
  }
  {
    // A MES start address that is not dword aligned: the enable fails, the MES is left halted.
    HostRig rig;
    rig.config.kiq.kiq_pipe.start_address = 0x140002;
    AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
    CHECK(!host.start_kiq() && host.status() == GcHostStatus::kLoad && host.load_error() == LoadError::BadImage);
    CHECK(rig.mmio.peek(at<gc::CpMesCntl>()) & (1u << 30));
    CHECK(rig.mmio.peek(at<gc::RlcCpSchedulers>()) == 0 && !host.kiq_running());
  }
  {
    // A BAR that does not reach the CP registers: the start fails as a register step.
    HostRig rig;
    RegisterModel small("small", 0x1000);
    AmdNavi3xGc tiny(small, kHeader);
    AmdNavi3xGcHost host(tiny, rig.time, rig.config);
    CHECK(!host.start_kiq() && host.status() == GcHostStatus::kLoad && !host.kiq_running());
  }
  {
    // A KIQ ring its owner never initialised (no fence slot for the KIQ's timeline): refused before any register write.
    HostRig rig;
    std::vector<uint32_t> words(1024, 0);
    amd_core::AmdCoreRing fresh(HostRig::ring_config(amd_core::RingType::kKiq, doorbell::kMesKiq), ArrayView<uint32_t>(words.data(), words.size()),
                                kKiqRingGpu, rig.wb, rig.core, &rig.doorbells);
    rig.config.kiq.ring = &fresh;
    AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
    CHECK(!host.start_kiq() && host.status() == GcHostStatus::kRing && rig.mmio.write_count() == 0);
  }
  // Configuration refusals.
  auto refused = [](void (*change)(HostRig&)) {
    HostRig r;
    change(r);
    AmdNavi3xGcHost h(r.g, r.time, r.config);
    return !h.start_kiq() && h.status() == GcHostStatus::kBadConfig && r.mmio.write_count() == 0;
  };
  CHECK(refused([](HostRig& r) { r.config.chip = nullptr; }));
  CHECK(refused([](HostRig& r) { r.config.kiq.kiq = nullptr; }));
  CHECK(refused([](HostRig& r) { r.config.kiq.ring = r.engines[2]->ring.get(); }));          // not a KIQ ring
  CHECK(refused([](HostRig& r) { r.rings[0].slot.type = MesQueueType::kCompute; }));         // a gfx ring for a compute slot
  CHECK(refused([](HostRig& r) { r.rings[1].slot.doorbell_index = doorbell::kGfxRing0; }));  // the ring rings another doorbell
  CHECK(refused([](HostRig& r) { r.rings[3].ring = nullptr; }));
  CHECK(refused([](HostRig& r) {
    static GcHostRing many[AmdNavi3xGcHost::kMaxRings + 1];
    r.config.rings = ArrayView<const GcHostRing>(many, AmdNavi3xGcHost::kMaxRings + 1);
  }));

  // Step 8: no loader, a failing loader, a working one.
  HostRig rig;
  rig.config.smu = nullptr;
  AmdNavi3xGcHost none(rig.g, rig.time, rig.config);
  CHECK(!none.load_smu_firmware() && none.status() == GcHostStatus::kNoSmu);
  rig.config.smu = &rig.smu;
  AmdNavi3xGcHost host(rig.g, rig.time, rig.config);
  rig.smu.ok = false;
  CHECK(!host.load_smu_firmware() && host.status() == GcHostStatus::kSmu && rig.smu.calls == 1);
  rig.smu.ok = true;
  CHECK(host.load_smu_firmware() && host.status() == GcHostStatus::kOk && rig.smu.calls == 2);
  CHECK(gc_host_status_name(GcHostStatus::kRingTest)[0] != 'u');
}

// --- 7.3 end to end: PSP load, RS64, Navi 31, with this host ---------------------------------------------------------------------------

struct Hdp final : IHdpFlush {
  bool flush_hdp() override { return true; }
};

HubEnableConfig hub_config() {
  HubEnableConfig c;
  c.fb_start = 0x0000008000000000ull;
  c.fb_end = 0x00000083FFFFFFFFull;
  c.gart_pde = 0x0000008000100001ull;
  c.gart_start = 0x00007FFF00000000ull;
  c.gart_end = 0x00007FFF1FFFFFFFull;
  c.scratch_page = 0x0000000123456000ull;
  c.dummy_page_bus = 0x00000ABCDEF01000ull;
  c.geometry.levels = 4;
  c.geometry.page_table_depth = 3;
  c.geometry.max_pfn = uint64_t{1} << 36;
  return c;
}

struct InitRig {
  HostRig h;
  Hdp hdp;
  AmdNavi3xHub gfxhub{h.mmio, gfxhub_table(kHeader), HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2)};
  HubEnableConfig hub = hub_config();
  GcStepInputs in;
  InitRig() {
    in.chip = &h.chip;
    in.gc = IpVersion{11, 0, 0};
    in.load = FirmwareLoadMethod::kPsp;
    in.cp = CpArchitecture::kRs64;
    in.limits = GcLimits{6, 2, 4, 10};
    in.gfx_pipes = 2;
    in.pfp_start = 0x10000;
    in.me_start = 0x20000;
    in.mec_start = 0x30000;
    in.gfxhub = &gfxhub;
    in.hub_config = &hub;
    in.hdp = &hdp;
    in.rlc.load = FirmwareLoadMethod::kPsp;
    in.rlc.csb_gpu = 0x0000008000200000ull;
    in.rlc.csb_bytes = 0x1000;
    in.interrupts.gfx_pipes = 2;
    in.interrupts.sdma_instances = 2;
    h.mmio.poke(at<gc::RlcRlcsBootloadStatus>(), 0x80000000);
    h.mmio.poke(at<gc::GbAddrConfig>(), 0x00000544);
    const hub::HubTable& t = gfxhub_table(kHeader);
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      h.mmio.poke(hub_at(t.eng0_ack, e * gfxhub.engine_stride()), 0xFFFF);
      if (t.eng0_sem.present) h.mmio.poke(hub_at(t.eng0_sem, e * gfxhub.engine_stride()), 1);
    }
  }
  uint64_t hub_at(hub::HubReg r, uint32_t extra = 0) const { return (uint64_t{reg::kGcSegmentBase[r.segment]} + r.index + extra) * 4; }
  void restart_engines() {
    h.kiq_engine.cp->restart();
    for (const auto& e : h.engines) e->cp->restart();
  }
};

void test_end_to_end() {
  InitRig rig;
  AmdNavi3xGcHost host(rig.h.g, rig.h.time, rig.h.config);
  AmdNavi3xGcSteps steps(rig.h.g, rig.h.time, rig.in, host);
  GcStepPlan plan;
  CHECK(plan_gc_init(steps.options(true, true, false), &plan));
  AmdNavi3xGcInit init(plan, steps);
  const GcInitResult r = init.init();
  CHECK(r.ok && init.initialised());
  CHECK(host.kiq_running() && host.mapped() == rig.h.rings.size() && host.status() == GcHostStatus::kOk);
  // The order of 7.3: the RLC resume and doorbell ranges, then the MES pipes, the KIQ HQD, the map, the ring tests, then interrupts.
  CHECK(rig.h.mmio.wrote_in_order({{at<gc::CpRbDoorbellRangeLower>(), (0x08Bu * 2) << 2}, {at<gc::CpMesCntl>(), 1u << 26 | 1u << 27},
                                   {at<gc::CpHqdActive>(), 1}, {at<gc::RlcCpSchedulers>(), 0xE800}}));
  CHECK(rig.h.kiq_packets(0xA2).size() == rig.h.rings.size());
  for (const auto& e : rig.h.engines) CHECK(e->cp->packets_of(0x79).size() == 1 && e->ring->ready());
  CHECK(gc::CpIntCntlRing0::kPrivRegIntEnable.take(rig.h.mmio.peek(at<gc::CpIntCntlRing0>())) == 1);
  CHECK(rig.h.mmio.violations().empty() && !rig.h.g.faulted());

  // Suspend: the queues unmapped through the KIQ, then the MES halted; resume runs the whole list again on the reprogrammed queues.
  CHECK(init.suspend());
  CHECK(rig.h.kiq_packets(0xA3).size() == rig.h.rings.size() && !host.kiq_running() && host.mapped() == 0);
  CHECK(rig.h.mmio.peek(at<gc::CpMesCntl>()) & (1u << 30));
  rig.restart_engines();
  CHECK(init.resume().ok && host.kiq_running() && host.mapped() == rig.h.rings.size());
  for (const auto& e : rig.h.engines) CHECK(e->cp->packets_of(0x79).size() == 2 && e->ring->ready());
  init.fini();
  CHECK(!host.kiq_running() && host.mapped() == 0);

  // A hung compute ring: the init stops at the ring tests and undoes the map and the KIQ (and the earlier steps).
  InitRig bad;
  AmdNavi3xGcHost bad_host(bad.h.g, bad.h.time, bad.h.config);
  AmdNavi3xGcSteps bad_steps(bad.h.g, bad.h.time, bad.in, bad_host);
  CHECK(plan_gc_init(bad_steps.options(true, true, false), &plan));
  AmdNavi3xGcInit bad_init(plan, bad_steps);
  bad.h.engines[3]->cp->stalled = true;
  const GcInitResult f = bad_init.init();
  CHECK(!f.ok && f.failed == GcStep::kRingTests && bad_init.steps_done() == 0);
  CHECK(bad_host.failed_ring() == 4 && !bad_host.kiq_running() && bad_host.mapped() == 0);
  CHECK(bad.h.kiq_packets(0xA3).size() == bad.h.rings.size());
  CHECK(bad.h.mmio.peek(at<gc::CpMesCntl>()) & (1u << 30));
  CHECK((bad.h.mmio.peek(bad.hub_at(gfxhub_table(kHeader).context0_cntl)) & 1) == 0);
}

}  // namespace

int main() {
  test_mes_kiq();
  test_legacy_kiq();
  test_map_and_rings();
  test_reset_ring();
  test_failures();
  test_end_to_end();
  if (g_failed != 0) {
    printf("AmdNavi3xGcHostTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xGcHostTest: all passed\n");
  return 0;
}
