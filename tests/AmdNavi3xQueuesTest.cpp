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

// Host test of the GC 11 kernel queues (Navi3x.md 3, 7.5 step 5, 10.2, 10.4): the kernel queue topology per chip and option, the KIQ
// queue mask, the SET_HW_RESOURCES contents per chip, the scheduler start against a model MES pipe (tests/FakeAmdCoreMes.hpp, AmdgpuCore's
// model) with every field checked at the byte offsets of Navi3x.MesApi.md, the version gates, failures at each frame, mapping, unmapping
// and preempting kernel queues through MES frames and through the KIQ ring (the GC 11 CP model of tests/FakeAmdNavi3xCp.hpp, packets
// decoded with the bit positions of Navi3x.md 10.4), refusals before anything is sent, a stalled KIQ, and several threads mapping at once.
#include <stdio.h>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdCoreMes.hpp"
#include "FakeAmdNavi3xCp.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xQueues.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
namespace amd_core = hardware::amd_core;
using amd_core::MesQueueType;
using amdcoretest::FakeAmdCoreMes;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t word(uint32_t api, uint32_t fw) { return api << 12 | fw; }
const ChipInfo& navi31() { return chip_info(Chip::kNavi31); }
const ChipInfo& phoenix() { return chip_info(Chip::kPhoenix1); }

void test_topology() {
  const KernelQueueTopology t = kernel_queue_topology(navi31(), {}).value();
  CHECK(t.gfx_pipes == 2 && t.gfx_rings == 2 && t.compute_rings == 8);
  CHECK(t.gfx[0].me == 0 && t.gfx[0].pipe == 0 && t.gfx[0].queue == 0 && t.gfx[0].doorbell_index == 0x08B && !t.gfx[0].high_priority);
  CHECK(t.gfx[1].pipe == 1 && t.gfx[1].queue == 0 && t.gfx[1].doorbell_index == 0x08C && t.gfx[1].high_priority);
  CHECK(t.gfx[0].type == MesQueueType::kGfx && t.compute[0].type == MesQueueType::kCompute);
  for (uint32_t i = 0; i < 8; ++i) {
    CHECK(t.compute[i].me == 1 && t.compute[i].pipe == i % 4 && t.compute[i].queue == i / 4 && t.compute[i].doorbell_index == 3 + i);
    CHECK(t.compute[i].high_priority == (i == 0));
  }
  // RS64 firmware or TMZ: one gfx pipe, one ring, no high-priority gfx ring.
  // 16.5: kernel queues disabled (user queues only) also leaves one gfx ring.
  for (const QueueTopologyOptions o : {QueueTopologyOptions{true, false, 8, false}, QueueTopologyOptions{false, true, 8, false},
                                       QueueTopologyOptions{false, false, 8, true}}) {
    const KernelQueueTopology one = kernel_queue_topology(navi31(), o).value();
    CHECK(one.gfx_pipes == 1 && one.gfx_rings == 1 && !one.gfx[0].high_priority);
  }
  // An APU: one gfx pipe; compute rings on 8-queue pipes.
  const KernelQueueTopology a = kernel_queue_topology(phoenix(), {}).value();
  CHECK(a.gfx_pipes == 1 && a.gfx_rings == 1 && a.compute_rings == 8 && a.compute[5].pipe == 1 && a.compute[5].queue == 1);
  // One compute ring has no high-priority ring.
  const KernelQueueTopology single = kernel_queue_topology(navi31(), {false, false, 1}).value();
  CHECK(single.compute_rings == 1 && !single.compute[0].high_priority);
  CHECK(kernel_queue_topology(navi31(), {false, false, 0}).value().compute_rings == 0);
  CHECK(!kernel_queue_topology(navi31(), {false, false, 9}));

  // KIQ mask: bit pipe * queues-per-pipe + queue.
  CHECK(kiq_compute_queue_mask(navi31(), t) == 0x3333);
  CHECK(kiq_compute_queue_mask(phoenix(), a) == 0x03030303);
  CHECK(kiq_compute_queue_mask(navi31(), single) == 0x1);
}

MesResourceInputs inputs() {
  static const uint32_t gc[6] = {0x1260, 0xA000, 0x1C000, 0x2402C00, 0x7, 0x99};
  static const uint32_t mm[2] = {0x1A000, 0x2408800};
  static const uint32_t os[1] = {0x4280};
  MesResourceInputs in;
  in.scheduler_version_word = word(1, 0x60);
  in.sdma_instances = 2;
  in.mes_doorbell_first_slot = 0x400;
  in.scheduler_context_gpu = 0x800000010000ull;
  in.query_status_fence_gpu = 0x800000011000ull;
  in.gc_bases = ArrayView<const uint32_t>(gc, 6);
  in.mmhub_bases = ArrayView<const uint32_t>(mm, 2);
  in.osssys_bases = ArrayView<const uint32_t>(os, 1);
  return in;
}

void test_hw_resources() {
  const KernelQueueTopology t = kernel_queue_topology(navi31(), {}).value();
  amd_core::MesHwResources r;
  CHECK(mes_hw_resources(navi31(), t, inputs(), &r) == QueueStatus::kOk);
  CHECK(r.vmid_mask_gfxhub == 0xFF00 && r.vmid_mask_mmhub == 0xFF00 && r.gds_size == 0x1000 && r.paging_vmid == 0);
  // 4 queues per pipe, 8 rings over 4 pipes: the first 2 queues of each pipe stay the kernel's.
  for (uint32_t p = 0; p < 8; ++p) CHECK(r.compute_hqd_mask[p] == (p < 4 ? 0xCu : 0u));
  CHECK(r.gfx_hqd_mask[0] == 0x2 && r.gfx_hqd_mask[1] == 0x2);
  CHECK(r.sdma_hqd_mask[0] == 0xFC && r.sdma_hqd_mask[1] == 0xFC);
  for (uint32_t l = 0; l < 5; ++l) CHECK(r.aggregated_doorbells[l] == 0x400 + 2 * l);
  CHECK(r.scheduler_context_address == 0x800000010000ull && r.query_status_fence_address == 0x800000011000ull);
  // The first five segments only.
  CHECK(r.gc_base[0] == 0x1260 && r.gc_base[3] == 0x2402C00 && r.gc_base[4] == 0x7 && r.gc_base[5] == 0);
  CHECK(r.mmhub_base[1] == 0x2408800 && r.mmhub_base[2] == 0 && r.osssys_base[0] == 0x4280 && r.osssys_base[1] == 0);
  CHECK(r.disable_reset && r.disable_mes_log && r.use_different_vmid_compute && r.enable_reg_active_poll && r.enable_level_process_quantum_check);
  CHECK(r.oversubscription_timer == 0 && !r.use_rs64mem_for_proc_gang_ctx && !r.event_logging && !r.limit_single_process);

  // RS64: one gfx pipe in use, the other pipe's mask 0.
  const KernelQueueTopology one = kernel_queue_topology(navi31(), {true, false, 8}).value();
  CHECK(mes_hw_resources(navi31(), one, inputs(), &r) == QueueStatus::kOk && r.gfx_hqd_mask[0] == 0x2 && r.gfx_hqd_mask[1] == 0);

  // An APU with one SDMA engine, a VF, the event log, firmware contexts, isolation, other kernel VMIDs.
  MesResourceInputs in = inputs();
  in.sdma_instances = 1;
  in.sriov = true;
  in.event_log = true;
  in.event_log_gpu = 0x800000020000ull;
  in.firmware_contexts = true;
  in.limit_single_process = true;
  in.kernel_vmids_gfxhub = 0x000F;
  const KernelQueueTopology a = kernel_queue_topology(phoenix(), {}).value();
  CHECK(mes_hw_resources(phoenix(), a, in, &r) == QueueStatus::kOk);
  for (uint32_t p = 0; p < 4; ++p) CHECK(r.compute_hqd_mask[p] == 0xFC);
  CHECK(r.gfx_hqd_mask[0] == 0 && r.gfx_hqd_mask[1] == 0 && r.sdma_hqd_mask[0] == 0xFC && r.sdma_hqd_mask[1] == 0);
  CHECK(r.vmid_mask_gfxhub == 0xFFF0 && r.vmid_mask_mmhub == 0xFF00);
  CHECK(r.oversubscription_timer == 50 && !r.disable_mes_log && r.event_logging && r.event_log_address == 0x800000020000ull);
  CHECK(r.use_rs64mem_for_proc_gang_ctx && r.limit_single_process);

  // Refusals.
  auto refused = [&](void (*change)(MesResourceInputs&)) {
    MesResourceInputs bad = inputs();
    change(bad);
    amd_core::MesHwResources untouched;
    untouched.gds_size = 77;
    return mes_hw_resources(navi31(), t, bad, &untouched) == QueueStatus::kBadConfig && untouched.gds_size == 77;
  };
  CHECK(refused([](MesResourceInputs& b) { b.sdma_instances = 0; }));
  CHECK(refused([](MesResourceInputs& b) { b.sdma_instances = 3; }));
  CHECK(refused([](MesResourceInputs& b) { b.scheduler_context_gpu = 0; }));
  CHECK(refused([](MesResourceInputs& b) { b.query_status_fence_gpu += 0x80; }));
  CHECK(refused([](MesResourceInputs& b) { b.event_log = true; }));
  CHECK(refused([](MesResourceInputs& b) { b.kernel_vmids_mmhub = 0x10000; }));
  CHECK(refused([](MesResourceInputs& b) { b.gc_bases = ArrayView<const uint32_t>(); }));
  CHECK(refused([](MesResourceInputs& b) { b.mes_doorbell_first_slot = 0xFFFFFFFCu; }));
  CHECK(mes_hw_resources(navi31(), t, inputs(), nullptr) == QueueStatus::kBadConfig);
}

// One MES scheduler pipe with AmdgpuCore's MES model on its doorbell.
struct MesRig {
  static constexpr uint64_t kWbGpu = 0x100000, kRingGpu = 0x200000, kResourceGpu = 0x300000;
  static constexpr uint32_t kDoorbellSlot = 0x16, kRingWords = 4096;
  RegisterModel bar{"mmio", 0x40000 * 4};
  RegisterModel doorbells{"doorbell", 0x1000};
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio{bar, time};
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ring_memory = std::vector<uint32_t>(kRingWords, 0);
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu};
  FakeAmdCoreMes fake{bar, false};
  std::unique_ptr<amd_core::AmdCoreRing> ring;
  std::unique_ptr<amd_core::AmdCoreFences> fences;
  std::unique_ptr<amd_core::AmdCoreMes> mes;

  explicit MesRig(uint32_t version) {
    amd_core::RingConfig c;
    c.type = amd_core::RingType::kMes;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = kDoorbellSlot;
    c.doorbell_64 = true;
    ring = std::make_unique<amd_core::AmdCoreRing>(c, ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, wb, mmio, &doorbells);
    CHECK(ring->init() == amd_core::RingError::kNone);
    fences = std::make_unique<amd_core::AmdCoreFences>(wb, ring->fence_slot(), amd_core::ring_defaults(amd_core::RingType::kMes).hw_submissions, time);
    amd_core::AmdCoreMes::Config config;
    config.generation = amd_core::MesGeneration::kMes11;
    config.version_word = version;
    mes = std::make_unique<amd_core::AmdCoreMes>(*ring, *fences, config);
    fake.map(kWbGpu, wb_memory.data(), wb_memory.size());
    fake.map(kRingGpu, ring_memory.data(), ring_memory.size());
    fake.attach_ring(kRingGpu, kRingWords, ring->slot_address(ring->rptr_slot()));
    doorbells.define(kDoorbellSlot * 4).width(8).on_write([this](uint64_t value) { fake.doorbell(value); });
  }
  std::vector<FakeAmdCoreMes::Frame> commands() const { return fake.commands(); }
};

uint32_t bit(uint32_t value, uint32_t n) { return (value >> n) & 1; }

void test_scheduler_start() {
  const KernelQueueTopology t = kernel_queue_topology(navi31(), {}).value();
  amd_core::MesHwResources r;
  CHECK(mes_hw_resources(navi31(), t, inputs(), &r) == QueueStatus::kOk);
  {
    MesRig rig(word(1, 0x60));
    MesSchedulerState state;
    CHECK(start_mes_scheduler(*rig.mes, r, {MesRig::kResourceGpu, false}, &state) == QueueStatus::kOk);
    CHECK(state.hw_resources_1_sent && !state.context_sizes_known && rig.fake.error.empty());
    const auto cmds = rig.commands();
    CHECK(cmds.size() == 3 && cmds[0].opcode == 0 && cmds[1].opcode == 19 && cmds[2].opcode == 11);
    if (cmds.size() == 3) {
      const auto& f = cmds[0];
      // SET_HW_RESOURCES at the offsets of Navi3x.MesApi.md.
      CHECK(f.dword(0x04) == 0xFF00 && f.dword(0x08) == 0xFF00 && f.dword(0x0C) == 0x1000 && f.dword(0x10) == 0);
      for (uint32_t p = 0; p < 8; ++p) CHECK(f.dword(0x14 + 4 * p) == (p < 4 ? 0xCu : 0u));
      CHECK(f.dword(0x34) == 2 && f.dword(0x38) == 2 && f.dword(0x3C) == 0xFC && f.dword(0x40) == 0xFC);
      for (uint32_t l = 0; l < 5; ++l) CHECK(f.dword(0x44 + 4 * l) == 0x400 + 2 * l);
      CHECK(f.qword(0x58) == 0x800000010000ull && f.qword(0x60) == 0x800000011000ull);
      CHECK(f.dword(0x68) == 0x1260 && f.dword(0x6C) == 0xA000 && f.dword(0x78) == 0x7 && f.dword(0x7C) == 0);
      CHECK(f.dword(0x88) == 0x1A000 && f.dword(0xA8) == 0x4280);
      const uint32_t flags = f.dword(0xD8);
      CHECK(bit(flags, 0) && bit(flags, 1) && bit(flags, 2) && bit(flags, 6) && bit(flags, 10) && !bit(flags, 9) && !bit(flags, 14) && !bit(flags, 17));
      CHECK(f.dword(0xDC) == 0);
      // SET_HW_RESOURCES_1.
      CHECK(bit(cmds[1].dword(0x1C), 0) == 1 && cmds[1].qword(0x34) == MesRig::kResourceGpu && cmds[1].qword(0x20) == 0 &&
            cmds[1].dword(0x28) == 0);
    }
  }
  {
    // Before 0x52 there is no SET_HW_RESOURCES_1, and no resource page is needed.
    MesRig rig(word(1, 0x51));
    MesSchedulerState state;
    CHECK(start_mes_scheduler(*rig.mes, r, {0, false}, &state) == QueueStatus::kOk && !state.hw_resources_1_sent);
    const auto cmds = rig.commands();
    CHECK(cmds.size() == 2 && cmds[0].opcode == 0 && cmds[1].opcode == 11);
  }
  {
    // A resource page is needed from 0x52 on: refused before anything is sent.
    MesRig rig(word(1, 0x52));
    MesSchedulerState state;
    CHECK(start_mes_scheduler(*rig.mes, r, {0x300800, false}, &state) == QueueStatus::kBadConfig && rig.fake.frames.empty());
    CHECK(start_mes_scheduler(*rig.mes, r, {MesRig::kResourceGpu, false}, nullptr) == QueueStatus::kBadConfig);
  }
  {
    // Firmware-kept contexts: the array sizes are read.
    amd_core::MesHwResources rc = r;
    rc.use_rs64mem_for_proc_gang_ctx = true;
    MesRig rig(word(1, 0x60));
    rig.fake.process_array_size = 64;
    rig.fake.gang_array_size = 256;
    MesSchedulerState state;
    CHECK(start_mes_scheduler(*rig.mes, rc, {MesRig::kResourceGpu, false}, &state) == QueueStatus::kOk);
    CHECK(state.context_sizes_known && state.process_contexts == 64 && state.gang_contexts == 256);
    const auto cmds = rig.commands();
    CHECK(cmds.size() == 4 && cmds[3].opcode == 11 && cmds[3].dword(0x04) == 0 && bit(cmds[0].dword(0xD8), 14));
    // Larger arrays than ADD_QUEUE can index are refused.
    MesRig big(word(1, 0x60));
    big.fake.gang_array_size = 513;
    CHECK(start_mes_scheduler(*big.mes, rc, {MesRig::kResourceGpu, false}, &state) == QueueStatus::kMesFailed && !state.context_sizes_known);
  }
  {
    // A VF with the MES info area.
    MesRig rig(word(1, 0x60));
    MesSchedulerState state;
    CHECK(start_mes_scheduler(*rig.mes, r, {MesRig::kResourceGpu, true}, &state) == QueueStatus::kOk);
    const auto cmds = rig.commands();
    CHECK(cmds.size() == 3 && cmds[1].qword(0x20) == MesRig::kResourceGpu + 4096 && cmds[1].dword(0x28) == 128 * 4096);
  }
  // A failure at each frame stops the start there.
  for (const uint32_t opcode : {0u, 19u}) {
    MesRig rig(word(1, 0x60));
    rig.fake.fail_opcodes.insert(opcode);
    MesSchedulerState state;
    CHECK(start_mes_scheduler(*rig.mes, r, {MesRig::kResourceGpu, false}, &state) == QueueStatus::kMesFailed);
    CHECK(state.mes_status == amd_core::MesStatus::kFailed && rig.commands().back().opcode == opcode);
  }
  {
    // A hung MES: the first frame times out.
    MesRig rig(word(1, 0x60));
    rig.fake.hung = true;
    MesSchedulerState state;
    CHECK(start_mes_scheduler(*rig.mes, r, {MesRig::kResourceGpu, false}, &state) == QueueStatus::kMesFailed);
    CHECK(state.mes_status == amd_core::MesStatus::kTimeout);
  }
}

std::vector<KernelQueueBinding> bindings(const KernelQueueTopology& t) {
  std::vector<KernelQueueBinding> out;
  for (uint32_t i = 0; i < t.gfx_rings; ++i) out.push_back({t.gfx[i], 0x500000ull + 0x1000 * i, 0x600000ull + 8 * i});
  for (uint32_t i = 0; i < t.compute_rings; ++i) out.push_back({t.compute[i], 0x700000ull + 0x1000 * i, 0x680000ull + 8 * i});
  return out;
}

void test_map_mes() {
  const KernelQueueTopology t = kernel_queue_topology(navi31(), {}).value();
  const std::vector<KernelQueueBinding> b = bindings(t);
  const ArrayView<const KernelQueueBinding> view(b.data(), b.size());
  CHECK(kernel_queue_map_path(true, amd_core::mes_features(amd_core::MesGeneration::kMes11, word(1, 0x47))) == MapPath::kMes);
  CHECK(kernel_queue_map_path(true, amd_core::mes_features(amd_core::MesGeneration::kMes11, word(1, 0x46))) == MapPath::kKiq);
  CHECK(kernel_queue_map_path(false, amd_core::mes_features(amd_core::MesGeneration::kMes11, word(1, 0x80))) == MapPath::kKiq);
  {
    MesRig rig(word(1, 0x60));
    CHECK(map_kernel_queues_mes(*rig.mes, view) == QueueStatus::kOk);
    const auto cmds = rig.commands();
    CHECK(cmds.size() == b.size());
    for (size_t i = 0; i < cmds.size() && i < b.size(); ++i) {
      const auto& f = cmds[i];
      CHECK(f.opcode == 2 && f.dword(0x48) == b[i].slot.doorbell_index * 2 && f.qword(0x4C) == b[i].mqd_gpu && f.qword(0x54) == b[i].wptr_gpu);
      CHECK(f.dword(0x6C) == (b[i].slot.type == MesQueueType::kGfx ? 0u : 1u) && bit(f.dword(0x90), 13) == 1);
      CHECK(f.dword(0xC0) == b[i].slot.pipe && f.dword(0xC4) == b[i].slot.queue);
      // Nothing of a user queue.
      CHECK(f.dword(0x04) == 0 && f.qword(0x08) == 0 && f.qword(0x20) == 0 && f.dword(0x8C) == 0);
    }
  }
  {
    MesRig rig(word(1, 0x46));
    CHECK(map_kernel_queues_mes(*rig.mes, view) == QueueStatus::kUnsupported && rig.fake.frames.empty());
  }
  {
    // A bad binding is refused before the first frame.
    MesRig rig(word(1, 0x60));
    std::vector<KernelQueueBinding> bad = b;
    bad.back().mqd_gpu |= 2;
    CHECK(map_kernel_queues_mes(*rig.mes, ArrayView<const KernelQueueBinding>(bad.data(), bad.size())) == QueueStatus::kBadConfig);
    bad = b;
    bad[0].slot.me = 1;   // a gfx queue on the compute ME
    CHECK(map_kernel_queues_mes(*rig.mes, ArrayView<const KernelQueueBinding>(bad.data(), bad.size())) == QueueStatus::kBadConfig);
    CHECK(rig.fake.frames.empty());
  }
  {
    // A failing ADD_QUEUE stops the mapping.
    MesRig rig(word(1, 0x60));
    rig.fake.fail_opcodes.insert(2);
    CHECK(map_kernel_queues_mes(*rig.mes, view) == QueueStatus::kMesFailed && rig.commands().size() == 1);
  }
  {
    // Unmap, unmap after a reset, preempt a gfx queue.
    MesRig rig(word(1, 0x60));
    CHECK(unmap_kernel_queue(MapPath::kMes, rig.mes.get(), nullptr, t.compute[5], false) == QueueStatus::kOk);
    CHECK(unmap_kernel_queue(MapPath::kMes, rig.mes.get(), nullptr, t.gfx[1], true) == QueueStatus::kOk);
    CHECK(preempt_kernel_gfx_queue(MapPath::kMes, rig.mes.get(), nullptr, t.gfx[0], 0x600100, 0x1234) == QueueStatus::kOk);
    const auto cmds = rig.commands();
    CHECK(cmds.size() == 3);
    if (cmds.size() == 3) {
      CHECK(cmds[0].opcode == 3 && cmds[0].dword(0x04) == 2 * (3 + 5) && cmds[0].qword(0x08) == 0 && bit(cmds[0].dword(0x10), 3) == 1);
      CHECK(bit(cmds[0].dword(0x10), 4) == 0 && cmds[0].dword(0x24) == 1 && cmds[0].dword(0x28) == 1 && cmds[0].dword(0x38) == 1);
      CHECK(bit(cmds[1].dword(0x10), 3) == 1 && bit(cmds[1].dword(0x10), 4) == 1 && cmds[1].dword(0x24) == 1 && cmds[1].dword(0x38) == 0);
      CHECK(bit(cmds[2].dword(0x10), 2) == 1 && bit(cmds[2].dword(0x10), 3) == 0 && cmds[2].qword(0x2C) == 0x600100 &&
            cmds[2].dword(0x34) == 0x1234 && cmds[2].dword(0x04) == 0x08B * 2);
    }
    // Before 0x60 an unmap after a reset is sent without remove_queue_after_reset.
    MesRig old(word(1, 0x5F));
    CHECK(unmap_kernel_queue(MapPath::kMes, old.mes.get(), nullptr, t.compute[0], true) == QueueStatus::kOk);
    CHECK(old.commands().size() == 1 && bit(old.commands()[0].dword(0x10), 4) == 0);
    // Refusals.
    CHECK(unmap_kernel_queue(MapPath::kMes, nullptr, nullptr, t.compute[0], false) == QueueStatus::kBadConfig);
    CHECK(preempt_kernel_gfx_queue(MapPath::kMes, rig.mes.get(), nullptr, t.compute[0], 0x600100, 1) == QueueStatus::kBadConfig);
    CHECK(preempt_kernel_gfx_queue(MapPath::kMes, rig.mes.get(), nullptr, t.gfx[0], 0x600102, 1) == QueueStatus::kBadConfig);
    CHECK(preempt_kernel_gfx_queue(MapPath::kMes, rig.mes.get(), nullptr, t.gfx[0], 0, 1) == QueueStatus::kBadConfig);
    CHECK(rig.commands().size() == 3);
  }
}

// The KIQ ring with the GC 11 CP model on its doorbell.
struct KiqRig {
  static constexpr uint64_t kWbGpu = 0x0000800000100000ull, kIbGpu = 0x0000800000400000ull, kRingGpu = 0x0000800000200000ull;
  static constexpr uint32_t kDoorbellSlot = 0x0;
  RegisterModel mmio{"gc", 0x100000};
  RegisterModel doorbells{"doorbells", 0x2000};
  FakeDriverTime time;
  std::vector<uint32_t> wb_words = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  std::vector<uint32_t> ib_words = std::vector<uint32_t>(64, 0);
  std::vector<uint32_t> ring_words = std::vector<uint32_t>(1024, 0);
  amd_core::AmdCoreMmio core{mmio, time};
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_words.data(), wb_words.size()), kWbGpu};
  std::unique_ptr<amd_core::AmdCoreRing> ring;
  std::unique_ptr<amd_core::AmdCoreFences> fences;
  std::unique_ptr<amd_core::AmdCoreKiq> kiq;
  std::unique_ptr<FakeAmdNavi3xCp> cp;
  KiqRig() {
    amd_core::RingConfig c;
    c.type = amd_core::RingType::kKiq;
    c.wptr_64 = true;
    c.use_doorbell = true;
    c.doorbell_slot = kDoorbellSlot;
    c.doorbell_64 = true;
    ring = std::make_unique<amd_core::AmdCoreRing>(c, ArrayView<uint32_t>(ring_words.data(), ring_words.size()), kRingGpu, wb, core, &doorbells);
    CHECK(ring->init() == amd_core::RingError::kNone);
    fences = std::make_unique<amd_core::AmdCoreFences>(wb, ring->fence_slot(), amd_core::ring_defaults(amd_core::RingType::kKiq).hw_submissions, time);
    kiq = std::make_unique<amd_core::AmdCoreKiq>(*ring, *fences, amd_core::CpGeneration::kGfx11, time);
    cp = std::make_unique<FakeAmdNavi3xCp>(mmio, doorbells, kDoorbellSlot, ArrayView<uint32_t>(ring_words.data(), ring_words.size()), wb_words,
                                           kWbGpu, ib_words, kIbGpu);
    cp->set_rptr_slot(ring->rptr_slot());
  }
};

uint32_t field(uint32_t value, uint32_t low, uint32_t high) { return (value >> low) & ((1u << (high - low + 1)) - 1); }
uint32_t count_of(uint32_t header) { return (header >> 16) & 0x3FFF; }

void test_map_kiq() {
  const KernelQueueTopology t = kernel_queue_topology(navi31(), {}).value();
  const std::vector<KernelQueueBinding> b = bindings(t);
  const ArrayView<const KernelQueueBinding> view(b.data(), b.size());
  {
    KiqRig rig;
    CHECK(map_kernel_queues_kiq(*rig.kiq, navi31(), view, 0x800000900000ull) == QueueStatus::kOk);
    const auto sr = rig.cp->packets_of(0xA0);
    CHECK(sr.size() == 1);
    if (sr.size() == 1) {
      CHECK(sr[0].size() == 8 && count_of(sr[0][0]) == 6);
      CHECK(field(sr[0][1], 0, 15) == 0 && field(sr[0][1], 16, 23) == 0xA && field(sr[0][1], 29, 31) == 0);
      CHECK(sr[0][2] == 0x3333 && sr[0][3] == 0 && sr[0][4] == 0x00009000 && sr[0][5] == 0x80 && sr[0][6] == 0 && sr[0][7] == 0);
    }
    const auto mq = rig.cp->packets_of(0xA2);
    CHECK(mq.size() == b.size());
    for (size_t i = 0; i < mq.size() && i < b.size(); ++i) {
      const auto& p = mq[i];
      const KernelQueueSlot& s = b[i].slot;
      const bool gfx = s.type == MesQueueType::kGfx;
      CHECK(p.size() == 7 && count_of(p[0]) == 5);
      CHECK(field(p[1], 4, 5) == 0 && field(p[1], 8, 11) == 0 && field(p[1], 13, 15) == s.queue && field(p[1], 16, 17) == s.pipe);
      CHECK(field(p[1], 18, 20) == (gfx ? 0u : 1u) && field(p[1], 21, 23) == 0 && field(p[1], 24, 25) == 0);
      CHECK(field(p[1], 26, 28) == (gfx ? 4u : 0u) && field(p[1], 29, 31) == 1);
      CHECK(p[2] == (s.doorbell_index * 2) << 2 && p[3] == static_cast<uint32_t>(b[i].mqd_gpu) && p[4] == 0);
      CHECK(p[5] == static_cast<uint32_t>(b[i].wptr_gpu) && p[6] == 0);
    }
    CHECK(rig.cp->bad == 0);
  }
  {
    // The MES scheduler queue through the KIQ.
    KiqRig rig;
    CHECK(map_mes_scheduler_queue_kiq(*rig.kiq, 0x500000, 0x600008) == QueueStatus::kOk);
    const auto mq = rig.cp->packets_of(0xA2);
    CHECK(mq.size() == 1 && field(mq[0][1], 18, 20) == 2 && field(mq[0][1], 26, 28) == 5 && field(mq[0][1], 16, 17) == 0 &&
          mq[0][2] == (0x00Bu * 2) << 2);
    CHECK(map_mes_scheduler_queue_kiq(*rig.kiq, 0x500000, 0x600004) == QueueStatus::kBadConfig);
  }
  {
    // Unmap (preempt and reset) and preempt-without-unmap through the KIQ.
    KiqRig rig;
    CHECK(unmap_kernel_queue(MapPath::kKiq, nullptr, rig.kiq.get(), t.compute[2], false) == QueueStatus::kOk);
    CHECK(unmap_kernel_queue(MapPath::kKiq, nullptr, rig.kiq.get(), t.gfx[0], true) == QueueStatus::kOk);
    CHECK(preempt_kernel_gfx_queue(MapPath::kKiq, nullptr, rig.kiq.get(), t.gfx[1], 0x0000800000100040ull, 0xABCD) == QueueStatus::kOk);
    const auto uq = rig.cp->packets_of(0xA3);
    CHECK(uq.size() == 3);
    if (uq.size() == 3) {
      CHECK(count_of(uq[0][0]) == 4 && field(uq[0][1], 0, 1) == 0 && field(uq[0][1], 26, 28) == 0 && field(uq[0][1], 29, 31) == 1);
      CHECK(uq[0][2] == (5u * 2) << 2 && uq[0][3] == 0 && uq[0][4] == 0 && uq[0][5] == 0);
      CHECK(field(uq[1][1], 0, 1) == 1 && field(uq[1][1], 26, 28) == 4 && uq[1][2] == (0x08Bu * 2) << 2);
      CHECK(field(uq[2][1], 0, 1) == 3 && uq[2][2] == (0x08Cu * 2) << 2 && uq[2][3] == 0x00100040 && uq[2][4] == 0x8000 && uq[2][5] == 0xABCD);
    }
    CHECK(unmap_kernel_queue(MapPath::kKiq, nullptr, nullptr, t.gfx[0], false) == QueueStatus::kBadConfig);
  }
  {
    // Refusals before any packet: a misaligned compute write pointer, a cleaner shader not 256-byte aligned, a queue the pipe lacks.
    KiqRig rig;
    std::vector<KernelQueueBinding> bad = b;
    bad.back().wptr_gpu += 4;
    CHECK(map_kernel_queues_kiq(*rig.kiq, navi31(), ArrayView<const KernelQueueBinding>(bad.data(), bad.size()), 0) == QueueStatus::kBadConfig);
    CHECK(map_kernel_queues_kiq(*rig.kiq, navi31(), view, 0x80) == QueueStatus::kBadConfig);
    bad = b;
    bad.back().slot.queue = 4;   // Navi 31 compute pipes have 4 queues
    CHECK(map_kernel_queues_kiq(*rig.kiq, navi31(), ArrayView<const KernelQueueBinding>(bad.data(), bad.size()), 0) == QueueStatus::kBadConfig);
    CHECK(rig.cp->packets.empty());
  }
  {
    // A stalled KIQ times out.
    KiqRig rig;
    rig.cp->stalled = true;
    CHECK(map_kernel_queues_kiq(*rig.kiq, navi31(), view, 0) == QueueStatus::kKiqFailed && rig.cp->packets.empty());
  }
  {
    // APU: 8-queue compute pipes.
    KiqRig rig;
    const KernelQueueTopology a = kernel_queue_topology(phoenix(), {}).value();
    const std::vector<KernelQueueBinding> ab = bindings(a);
    CHECK(map_kernel_queues_kiq(*rig.kiq, phoenix(), ArrayView<const KernelQueueBinding>(ab.data(), ab.size()), 0) == QueueStatus::kOk);
    const auto sr = rig.cp->packets_of(0xA0);
    CHECK(sr.size() == 1 && sr[0][2] == 0x03030303);
  }
}

void test_threads() {
  // Several threads map and unmap at once through one MES pipe; the pipe's lock keeps the frames whole.
  MesRig rig(word(1, 0x60));
  const KernelQueueTopology t = kernel_queue_topology(navi31(), {}).value();
  const std::vector<KernelQueueBinding> b = bindings(t);
  std::vector<std::thread> threads;
  int failures = 0;
  for (uint32_t n = 0; n < 4; ++n) {
    threads.emplace_back([&, n] {
      for (uint32_t round = 0; round < 8; ++round) {
        const KernelQueueBinding& q = b[(n + round) % b.size()];
        if (map_kernel_queues_mes(*rig.mes, ArrayView<const KernelQueueBinding>(&q, 1)) != QueueStatus::kOk) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
        if (unmap_kernel_queue(MapPath::kMes, rig.mes.get(), nullptr, q.slot, false) != QueueStatus::kOk) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(failures == 0 && rig.fake.error.empty() && rig.commands().size() == 64);
}

}  // namespace

int main() {
  test_topology();
  test_hw_resources();
  test_scheduler_start();
  test_map_mes();
  test_map_kiq();
  test_threads();
  if (g_failed != 0) {
    printf("AmdNavi3xQueuesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xQueuesTest: all passed\n");
  return 0;
}
