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

// Host test of the GFX8 compute-scheduler queues (docs/Hardware/AMD/VolcanicIslandsPolaris.Kfd.md) against tests/FakeAmdPolarisGpu.hpp
// and tests/FakeAmdPolarisCp.hpp: the per-chip support table, every HIQ packet word by word with its refusals and a full writer, the
// user MQD of section 3 (CU-mask spreading, priorities, EOP size, AQL, trap handler, CWSR, HIQ), the CWSR sizes, the apertures and the
// per-VMID registers, the PASID binding with its timeout, the SDMA user queues (MQD, load, destroy, idle time-out), the direct HQD load,
// dump, occupancy and removal with the IQ-timer workaround, and the hardware scheduler on a started CP: the HIQ, SET_RESOURCES, run
// lists with processes and queues sent and preempted, a lost fence, allocation failures, and several threads adding queues at once.
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisCp.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisKfd.hpp"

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

namespace mqdw = reg::vi_mqd;
namespace sdmaw = reg::vi_sdma_mqd;

constexpr uint64_t kGartStart = 0xFFF0000000ull;
constexpr uint64_t kGartBytes = 256ull << 20;

uint32_t word_of(uint32_t index) { return 128 + index - reg::kCpMqdBaseAddr; }

GfxConfig config_of(Chip chip) {
  GfxConfig config;
  BiosGfxCounts bios{4, 1, 4, 8, 9, 16};
  const bool fixed = chip_info(chip).apu || chip == Chip::Topaz || chip == Chip::Tonga || chip == Chip::Fiji;
  if (!gfx_config(chip_info(chip), fixed ? nullptr : &bios, &config)) printf("FAILED: gfx_config\n");
  return config;
}

std::vector<uint32_t> words_of(const std::vector<uint32_t>& storage, const AmdPolarisCommandWriter& w) {
  return std::vector<uint32_t>(storage.begin(), storage.begin() + static_cast<long>(w.size()));
}

// One chip with a started CP (the CpTest machine) and its GART.
struct Machine {
  explicit Machine(Chip chip)
      : gpu(chip_info(chip).apu),
        cp_model(gpu, gart),
        bar(gpu, cp_model),
        access(bar, time, chip_info(chip)),
        table(kGartBytes / 4096 * 8),
        gart(access, table, 0xF400000000ull, GartPlacement{kGartStart, kGartBytes}, 0x9000),
        doorbells(cp_model),
        cp(access, &doorbells),
        gfx(config_of(chip)) {
    if (!gart.initialize()) printf("FAILED: GART initialize\n");
    gpu.poke(reg::kGrbmStatus2, kGrbmStatus2Idle);
    cp_model.check_mec_range = chip != Chip::Topaz && chip != Chip::Tonga;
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

  bool bring_up() {
    if (cp.assign(kDefaultKernelComputeRings) != CpStatus::Done) return false;
    if (graphics_memory.allocate(arena, gart, false) != VmResult::Done) return false;
    if (kiq_memory.allocate(arena, gart, true) != VmResult::Done) return false;
    for (uint32_t i = 0; i < cp.compute_count(); ++i) {
      if (compute_memory[i].allocate(arena, gart, true) != VmResult::Done) return false;
      compute_configs[i] = compute_memory[i].config();
    }
    CpStartConfig c;
    c.gfx = &gfx;
    c.raster = default_raster_config(access.info().chip);
    c.graphics = &graphics_memory.config();
    c.kiq = &kiq_memory.config();
    c.compute = ArrayView<const CpRingConfig>(compute_configs, cp.compute_count());
    return cp.start(c) == CpStatus::Done;
  }
};

void test_support() {
  CHECK(!kfd_support(chip_info(Chip::Topaz), false).supported);
  CHECK(!kfd_support(chip_info(Chip::Stoney), false).supported);
  const KfdSupport carrizo = kfd_support(chip_info(Chip::Carrizo), false);
  CHECK(carrizo.supported && carrizo.cwsr && !carrizo.needs_pcie_atomics);
  CHECK_EQ(carrizo.target_version, 80001);
  const KfdSupport tonga = kfd_support(chip_info(Chip::Tonga), false);
  CHECK(tonga.supported && !tonga.cwsr && tonga.needs_pcie_atomics);
  CHECK_EQ(tonga.target_version, 80002);
  CHECK_EQ(tonga.eop_bytes, 0x8000);
  for (const Chip chip : {Chip::Fiji, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    const KfdSupport s = kfd_support(chip_info(chip), false);
    CHECK(s.supported && s.cwsr);
    CHECK_EQ(s.target_version, 80003);
    CHECK_EQ(s.eop_bytes, 4096);
  }
  // Virtual functions: Fiji and Polaris 10 only, without the PCIe atomics requirement.
  CHECK(kfd_support(chip_info(Chip::Fiji), true).supported);
  CHECK(!kfd_support(chip_info(Chip::Polaris10), true).needs_pcie_atomics);
  for (const Chip chip : {Chip::Carrizo, Chip::Tonga, Chip::Polaris11, Chip::Polaris12, Chip::VegaM}) {
    CHECK(!kfd_support(chip_info(chip), true).supported);
  }
}

void test_packets() {
  std::vector<uint32_t> storage(64);
  {
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(storage.data(), storage.size()));
    KfdSetResources r;
    r.unmap_latency = 20;
    r.queue_mask = 0x0000FF00FFFFFF00ull;
    CHECK(pm4_kfd_set_resources(w, r));
    const std::vector<uint32_t> expected = {pm4_type3(0xA0, 7), 0xFF00u | 20u << 16 | 1u << 29, 0xFFFFFF00u, 0x0000FF00u, 0, 0, 0, 0};
    CHECK(words_of(storage, w) == expected);
    r.vmid_mask = 0x10000;
    CHECK(!pm4_kfd_set_resources(w, r));
  }
  {
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(storage.data(), storage.size()));
    KfdRunList l;
    l.ib_address = 0x0000123456789ABCull;
    l.ib_dwords = 0x123;
    l.process_count = 3;
    l.chain = true;
    CHECK(pm4_run_list(w, l));
    const std::vector<uint32_t> expected = {pm4_type3(0xA5, 3), 0x56789ABCu, 0x1234u, 0x123u | 1u << 20 | 1u << 23 | 3u << 24};
    CHECK(words_of(storage, w) == expected);
    l.ib_address |= 2;
    CHECK(!pm4_run_list(w, l));
    l.ib_address = 0x1000;
    l.process_count = 16;
    CHECK(!pm4_run_list(w, l));
    l.process_count = 1;
    l.ib_dwords = 0;
    CHECK(!pm4_run_list(w, l));
  }
  {
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(storage.data(), storage.size()));
    KfdMapProcess m;
    m.pasid = 0x8001;
    m.page_directory = 0x2345678000ull;
    m.sh_mem_bases = 0x20002000;
    m.sh_mem_config = 0x6C;
    m.hidden_private_base = 0xABC;
    m.gds_address = 0x1122334455ull;
    m.gws_entries = 2;
    m.oac_entries = 3;
    m.gds_size = 4;
    m.queue_count = 5;
    m.completion_signal = 0xAABBCCDD11ull;
    CHECK(pm4_map_process(w, m));
    CHECK_EQ(w.size(), kMapProcessDwords);
    CHECK_EQ(storage[0], pm4_type3(0xA1, 15));
    CHECK_EQ(storage[1], 0x8001u | 10u << 25);
    CHECK_EQ(storage[2], 0x2345678u);
    CHECK_EQ(storage[3], 0);
    CHECK_EQ(storage[4], 0x20002000u);
    CHECK_EQ(storage[5], 0x6Cu);
    CHECK_EQ(storage[6], kApe1DisabledBase);
    CHECK_EQ(storage[7], kApe1DisabledLimit);
    CHECK_EQ(storage[8], 0xABCu);
    CHECK_EQ(storage[11], 0x22334455u);
    CHECK_EQ(storage[12], 0x11u);
    CHECK_EQ(storage[13], 2u | 3u << 8 | 4u << 16 | 5u << 22);
    CHECK_EQ(storage[14], 0xBBCCDD11u);
    CHECK_EQ(storage[15], 0xAAu);
    m.page_directory += 8;
    CHECK(!pm4_map_process(w, m));
    m.page_directory = 0;
    m.queue_count = 0x400;
    CHECK(!pm4_map_process(w, m));
  }
  {
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(storage.data(), storage.size()));
    KfdMapQueue q;
    q.doorbell = 0x1234;
    q.mqd_address = 0xFFF0001000ull;
    q.wptr_address = 0x0000700000000008ull;
    CHECK(pm4_kfd_map_queues(w, q));
    const std::vector<uint32_t> expected = {pm4_type3(0xA2, 6), 1u << 4 | 1u << 29, 0x1234u << 2, 0xF0001000u, 0xFFu, 8u, 0x7000u};
    CHECK(words_of(storage, w) == expected);
    w.reset();
    q.firmware_chooses = false;
    q.slot = CpQueueId{2, 3, 5};
    q.type = KfdQueueType::StaticLowLatency;
    q.check_disable = true;
    CHECK(pm4_kfd_map_queues(w, q));
    CHECK_EQ(storage[1], 3u << 21 | 1u << 29);
    CHECK_EQ(storage[2], 2u | 0x1234u << 2 | 5u << 26 | 3u << 29 | 1u << 31);
    w.reset();
    q.engine = KfdEngine::Sdma1;
    q.firmware_chooses = true;
    CHECK(pm4_kfd_map_queues(w, q));
    CHECK_EQ(storage[1], 3u << 21 | 3u << 26 | 1u << 29 | 1u << 4);
    q.slot = CpQueueId{3, 0, 0};
    q.firmware_chooses = false;
    q.engine = KfdEngine::Compute;
    CHECK(!pm4_kfd_map_queues(w, q));
    q.firmware_chooses = true;
    q.doorbell = 1u << 21;
    CHECK(!pm4_kfd_map_queues(w, q));
  }
  {
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(storage.data(), storage.size()));
    KfdUnmap u;
    CHECK(pm4_kfd_unmap_queues(w, u));
    const std::vector<uint32_t> all = {pm4_type3(0xA3, 5), 2u << 4, 0, 0, 0, 0};
    CHECK(words_of(storage, w) == all);
    w.reset();
    u.select = KfdUnmapSelect::Pasid;
    u.pasid = 0x42;
    u.action = Pm4UnmapAction::Reset;
    CHECK(pm4_kfd_unmap_queues(w, u));
    CHECK_EQ(storage[1], 1u | 1u << 4);
    CHECK_EQ(storage[2], 0x42u);
    w.reset();
    u.select = KfdUnmapSelect::Doorbells;
    u.doorbell_count = 3;
    u.doorbells[0] = 0x10;
    u.doorbells[1] = 0x11;
    u.doorbells[2] = 0x12;
    u.engine = KfdEngine::Sdma0;
    CHECK(pm4_kfd_unmap_queues(w, u));
    const std::vector<uint32_t> bells = {pm4_type3(0xA3, 5), 1u | 2u << 26 | 3u << 29, 0x40u, 0x44u, 0x48u, 0};
    CHECK(words_of(storage, w) == bells);
    u.doorbell_count = 5;
    CHECK(!pm4_kfd_unmap_queues(w, u));
    u.doorbell_count = 0;
    CHECK(!pm4_kfd_unmap_queues(w, u));
    u.select = KfdUnmapSelect::Pasid;
    u.pasid = 0;
    CHECK(!pm4_kfd_unmap_queues(w, u));
  }
  // A full writer refuses at every size and stays failed.
  for (uint32_t room = 0; room < kMapProcessDwords; ++room) {
    std::vector<uint32_t> small(room + 1);
    AmdPolarisCommandWriter w(ArrayView<uint32_t>(small.data(), room));
    CHECK(!pm4_map_process(w, KfdMapProcess{}));
    CHECK(!w.ok());
  }
}

KfdQueueParams user_queue() {
  KfdQueueParams p;
  p.doorbell = 0x400;
  p.ring_address = 0x0000100000000000ull;
  p.ring_bytes = 64 * 1024;
  p.rptr_address = 0x0000200000000080ull;
  p.wptr_address = 0x0000200000000100ull;
  p.eop_address = 0xFFF0010000ull;
  p.eop_bytes = 4096;
  p.mqd_address = 0xFFF0011000ull;
  p.vmid = 9;
  p.priority = 7;
  return p;
}

void test_mqd() {
  CHECK_EQ(kfd_pipe_priority(0), 0);
  CHECK_EQ(kfd_pipe_priority(6), 0);
  CHECK_EQ(kfd_pipe_priority(7), 1);
  CHECK_EQ(kfd_pipe_priority(10), 1);
  CHECK_EQ(kfd_pipe_priority(11), 2);
  CHECK_EQ(kfd_pipe_priority(15), 2);
  CHECK_EQ(kfd_eop_size(4096), 9);
  CHECK_EQ(kfd_eop_size(0x8000), 0xA);
  CHECK_EQ(kfd_eop_size(1 << 20), 0xA);
  CHECK_EQ(kfd_eop_size(32), 2);

  const ChipInfo& info = chip_info(Chip::Polaris10);
  const GfxConfig config = config_of(Chip::Polaris10);
  std::vector<uint32_t> mqd(kMqdAllocationDwords, 0xDEADBEEFu);
  ArrayView<uint32_t> view(mqd.data(), mqd.size());
  KfdQueueParams p = user_queue();
  CHECK(kfd_mqd_init(info, config, p, view));
  CHECK_EQ(mqd[mqdw::kHeader], kMqdHeader);
  CHECK_EQ(mqd[mqdw::kComputePipelinestatEnable], 1);
  CHECK_EQ(mqd[mqdw::kComputePerfcountEnable], 0);
  CHECK_EQ(mqd[mqdw::kComputeStaticThreadMgmtSe0], 0xFFFFFFFFu);
  CHECK_EQ(mqd[mqdw::kComputeStaticThreadMgmtSe3], 0xFFFFFFFFu);
  CHECK_EQ(mqd[word_of(reg::kCpHqdPersistentState)], 1u | 0x53u << 8);
  CHECK_EQ(mqd[mqdw::kCpMqdControl], 1u << 8 | 3u << 27);
  CHECK_EQ(mqd[mqdw::kCpHqdQuantum], 1u | 1u << 4 | 1u << 8);
  CHECK_EQ(mqd[mqdw::kCpHqdPipePriority], 1);
  CHECK_EQ(mqd[mqdw::kCpHqdQueuePriority], 0);
  CHECK_EQ(mqd[mqdw::kCpHqdEopRptr], 1u << 31);
  CHECK_EQ(mqd[mqdw::kCpHqdPqControl], 13u | 5u << 8 | 3u << 15);
  CHECK_EQ(mqd[mqdw::kCpHqdPqBaseLo], 0x00000000u);
  CHECK_EQ(mqd[mqdw::kCpHqdPqBaseHi], 0x10u);
  CHECK_EQ(mqd[mqdw::kCpHqdPqRptrReportAddrLo], 0x80u);
  CHECK_EQ(mqd[mqdw::kCpHqdPqRptrReportAddrHi], 0x2000u);
  CHECK_EQ(mqd[mqdw::kCpHqdPqWptrPollAddrLo], 0x100u);
  CHECK_EQ(mqd[mqdw::kCpHqdPqDoorbellControl], 0x400u << 2 | 1u << 30);
  CHECK_EQ(mqd[mqdw::kCpHqdEopControl], 9u | 3u << 15);
  CHECK_EQ(mqd[mqdw::kCpHqdEopBaseAddrLo], 0xFFF00100u);
  CHECK_EQ(mqd[mqdw::kCpHqdIbControl], 3u << 20 | 3u << 27);
  CHECK_EQ(mqd[mqdw::kCpHqdIqTimer], 3u << 27);
  CHECK_EQ(mqd[mqdw::kCpHqdCtxSaveControl], 0);
  CHECK_EQ(mqd[mqdw::kCpHqdVmid], 9);
  CHECK_EQ(mqd[mqdw::kCpHqdIqRptr], 0);
  CHECK_EQ(mqd[mqdw::kComputePgmRsrc2], 0);
  CHECK_EQ(mqd[mqdw::kCpHqdActive], 0);
  CHECK_EQ(mqd[500], 0);   // zeroed beyond the fields

  // AQL, HIQ, trap handler, CWSR, performance counters, high priority.
  p.aql = true;
  p.hiq = true;
  p.perfcount = true;
  p.priority = 15;
  p.tba = 0x0000000000001000ull;
  p.tma = 0x0000000000002000ull;
  p.ctx_save_address = 0x0000300000000000ull;
  p.ctx_save_bytes = 0x200000;
  p.control_stack_bytes = 0x3000;
  CHECK(kfd_mqd_init(info, config, p, view));
  CHECK_EQ(mqd[mqdw::kCpHqdPqControl], 13u | 5u << 8 | 3u << 15 | 2u << 25 | 1u << 27 | 1u << 30 | 1u << 31);
  CHECK_EQ(mqd[mqdw::kCpHqdIqRptr], 1);
  CHECK_EQ(mqd[mqdw::kComputePerfcountEnable], 1);
  CHECK_EQ(mqd[mqdw::kCpHqdPipePriority], 2);
  CHECK_EQ(mqd[mqdw::kComputeTbaLo], 0x10);
  CHECK_EQ(mqd[mqdw::kComputeTmaLo], 0x20);
  CHECK_EQ(mqd[mqdw::kComputePgmRsrc2], 1u << 6);
  CHECK_EQ(mqd[word_of(reg::kCpHqdPersistentState)], 1u | 0x53u << 8 | 1u << 30);
  CHECK_EQ(mqd[mqdw::kCpHqdCtxSaveControl], 3u << 1);
  CHECK_EQ(mqd[mqdw::kCpHqdCtxSaveBaseAddrLo], 0);
  CHECK_EQ(mqd[mqdw::kCpHqdCtxSaveBaseAddrHi], 0x3000u);
  CHECK_EQ(mqd[mqdw::kCpHqdCtxSaveSize], 0x200000u);
  CHECK_EQ(mqd[mqdw::kCpHqdCntlStackSize], 0x3000u);
  CHECK_EQ(mqd[mqdw::kCpHqdCntlStackOffset], 0x3000u);
  CHECK_EQ(mqd[mqdw::kCpHqdWgStateOffset], 0x3000u);
  // Tonga has no CWSR.
  CHECK(!kfd_mqd_init(chip_info(Chip::Tonga), config_of(Chip::Tonga), p, view));
  p.ctx_save_address = 0;
  CHECK(kfd_mqd_init(chip_info(Chip::Tonga), config_of(Chip::Tonga), p, view));

  // A user CU mask: Polaris 10 here has 4 SEs x 1 SH x 9 CUs. CUs 0, 9 (SE 1 CU 0), 20 (SE 2 CU 2), 35 (SE 3 CU 8).
  const uint32_t mask_words[2] = {1u | 1u << 9 | 1u << 20, 1u << 3};
  p = user_queue();
  p.cu_mask = ArrayView<const uint32_t>(mask_words, 2);
  CHECK(kfd_mqd_init(info, config, p, view));
  CHECK_EQ(mqd[mqdw::kComputeStaticThreadMgmtSe0], 1);
  CHECK_EQ(mqd[mqdw::kComputeStaticThreadMgmtSe1], 1);
  CHECK_EQ(mqd[mqdw::kComputeStaticThreadMgmtSe2], 4);
  CHECK_EQ(mqd[mqdw::kComputeStaticThreadMgmtSe3], 1u << 8);
  // Two SHs per SE (Tonga: 4 SEs, 2 SHs?), whatever the chip gives: SH 1's CUs land in bits 31:16.
  GfxConfig two_sh = config;
  two_sh.shader_engines = 1;
  two_sh.sh_per_se = 2;
  two_sh.cu_per_sh = 4;
  uint32_t out[4] = {};
  const uint32_t bits = 0x30;   // CUs 4 and 5: SH 1 CUs 0 and 1
  CHECK(kfd_spread_cu_mask(two_sh, ArrayView<const uint32_t>(&bits, 1), out));
  CHECK_EQ(out[0], 0x3u << 16);
  CHECK_EQ(out[1], 0);
  const uint32_t none = 1u << 31;   // beyond the chip's CUs
  CHECK(!kfd_spread_cu_mask(two_sh, ArrayView<const uint32_t>(&none, 1), out));

  // Refusals: nothing written.
  auto refused = [&](const KfdQueueParams& bad) {
    std::fill(mqd.begin(), mqd.end(), 0x5A5A5A5Au);
    CHECK(!kfd_mqd_init(info, config, bad, view));
    CHECK_EQ(mqd[0], 0x5A5A5A5Au);
  };
  KfdQueueParams bad = user_queue();
  bad.ring_bytes = 3 * 1024;
  refused(bad);
  bad = user_queue();
  bad.ring_bytes = 512;
  refused(bad);
  bad = user_queue();
  bad.ring_address += 0x80;
  refused(bad);
  bad = user_queue();
  bad.wptr_address += 2;
  refused(bad);
  bad = user_queue();
  bad.eop_bytes = 16;
  refused(bad);
  bad = user_queue();
  bad.vmid = 16;
  refused(bad);
  bad = user_queue();
  bad.priority = 16;
  refused(bad);
  bad = user_queue();
  bad.doorbell = 1u << 21;
  refused(bad);
  bad = user_queue();
  bad.tba = 0x1000;   // a TBA without a TMA
  refused(bad);
  bad = user_queue();
  bad.ctx_save_address = 0x1000;
  bad.ctx_save_bytes = 0x1000;
  bad.control_stack_bytes = 0x1000;   // the control stack fills the whole save area
  refused(bad);
  bad = user_queue();
  const uint32_t beyond[3] = {0, 0, 1};   // CU 64: Polaris 10 has 36
  bad.cu_mask = ArrayView<const uint32_t>(beyond, 3);
  refused(bad);
  std::vector<uint32_t> short_mqd(kMqdAllocationDwords - 1);
  CHECK(!kfd_mqd_init(info, config, user_queue(), ArrayView<uint32_t>(short_mqd.data(), short_mqd.size())));
}

void test_cwsr_sizes() {
  // Polaris 10: 36 CUs, 4 arrays, 1 per engine: waves = min(1440, 2048) = 1440.
  const CwsrSizes s = cwsr_sizes(36, 4, 1, false);
  CHECK_EQ(s.waves, 1440);
  CHECK_EQ(s.control_stack, (1440 * 8 + 8 + 40 + 4095) / 4096 * 4096);
  CHECK_EQ(s.workgroup_data, 36ull * (0x40000 + 0x4000 + 0x10000 + 0x1000));
  CHECK_EQ(s.save_area, s.control_stack + s.workgroup_data);
  CHECK_EQ(s.debugger, 0);
  // Arrays limiting: 64 CUs, 2 arrays, 2 per engine: min(2560, 512) = 512.
  const CwsrSizes d = cwsr_sizes(64, 2, 2, true);
  CHECK_EQ(d.waves, 512);
  CHECK_EQ(d.control_stack, 8192);   // 4096 + 48 rounds up to two pages
  CHECK_EQ(d.debugger, 512 * 32);
  CHECK_EQ(cwsr_sizes(3, 1, 1, true).debugger, 120 * 32);
  CHECK_EQ(cwsr_sizes(8, 1, 0, false).waves, 0);
}

void test_apertures() {
  CHECK_EQ(kfd_aperture_nybble(), 2);
  CHECK_EQ(kfd_sh_mem_bases(), 0x20002000u);
  CHECK_EQ(kfd_sh_mem_config(true), 3u << 3 | kMtypeUc << 5 | kMtypeUc << 8);
  CHECK_EQ(kfd_sh_mem_config(false), 3u << 3 | kMtypeNc << 5 | kMtypeNc << 8);
  CHECK_EQ(kfd_sdma_virtual_addr(), 2u << 8);
  uint32_t base = 0, limit = 0;
  CHECK(kfd_ape1(0x0000123400000000ull, 0x10000000ull, &base, &limit));
  CHECK_EQ(base, 0x12340000u);
  CHECK_EQ(limit, 0x12340FFFu);
  CHECK(!kfd_ape1(0x0000123400008000ull, 0x10000, &base, &limit));   // low 16 bits of the base not 0
  CHECK(!kfd_ape1(0x0000123400000000ull, 0x8000, &base, &limit));    // limit's low bits not 0xFFFF
  CHECK(!kfd_ape1(0x0000800000000000ull, 0x10000, &base, &limit));   // bit 47 set
  CHECK(!kfd_ape1(0x0000123400000000ull, 0, &base, &limit));
  CHECK(!kfd_ape1(0xFFFFFFFFFFFF0000ull, 0x20000, &base, &limit));   // wraps

  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  KfdVmidState state{kfd_sh_mem_config(true), kfd_sh_mem_bases(), 0x1234, 0x5678};
  CHECK(kfd_program_vmid(access, 9, state));
  bool seen_bases = false;
  for (const auto& w : gpu.selected_writes()) {
    if (w.index == reg::kShMemBases) {
      seen_bases = true;
      CHECK_EQ(w.value, 0x20002000u);
      CHECK_EQ(w.srbm, 9u << 4);
    }
    if (w.index == reg::kShMemApe1Limit) CHECK_EQ(w.value, 0x5678);
  }
  CHECK(seen_bases);
  CHECK_EQ(gpu.peek(reg::kSrbmGfxCntl), 0);
  CHECK(!kfd_program_vmid(access, 7, state));
  CHECK(!kfd_program_vmid(access, 16, state));
  CHECK(kfd_set_page_directory(access, 10, 0x123456000ull));
  CHECK_EQ(gpu.peek(reg::kVmContext8PageTableBaseAddr + 2), 0x123456u);
  CHECK(!kfd_set_page_directory(access, 10, 0x123456800ull));
  CHECK(!kfd_set_page_directory(access, 8, 1ull << 40));

  // PASID binding: the update status shows the VMID's bit.
  gpu.poke(kAtcVmidPasidMappingUpdateStatus, 1u << 11);
  CHECK(kfd_bind_pasid(access, 11, 0x77));
  CHECK_EQ(gpu.peek(reg::kAtcVmid0PasidMapping + 11), 0x77u | 1u << 31);
  CHECK_EQ(gpu.peek(reg::kIhVmid0Lut + 11), 0x77u | 1u << 31);
  CHECK(gpu.writes_to(kAtcVmidPasidMappingUpdateStatus) == std::vector<uint32_t>{1u << 11});
  CHECK(kfd_bind_pasid(access, 11, 0));
  CHECK_EQ(gpu.peek(reg::kIhVmid0Lut + 11), 0);
  // The bit never comes: false, the lookup table untouched.
  gpu.poke(kAtcVmidPasidMappingUpdateStatus, 0);
  gpu.poke(reg::kIhVmid0Lut + 12, 0xAB);
  CHECK(!kfd_bind_pasid(access, 12, 0x99));
  CHECK_EQ(gpu.peek(reg::kIhVmid0Lut + 12), 0xAB);
  CHECK(!kfd_bind_pasid(access, 12, 0x10000));
  CHECK(!kfd_bind_pasid(access, 3, 1));

  gpu.clear_log();
  kfd_pipe_interrupts(access, 1, 2, true);
  bool seen = false;
  for (const auto& w : gpu.selected_writes()) {
    if (w.index != reg::kCpcIntCntl) continue;
    seen = true;
    CHECK_EQ(w.value, 1u << 26 | 1u << 24);
    CHECK_EQ(w.srbm, AmdPolarisAccess::srbm_value(1, 2, 0, 0));
  }
  CHECK(seen);
}

void test_sdma() {
  FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  CHECK_EQ(kfd_sdma_register(1, 1, reg::kSdma0Rlc0RbCntl), reg::kSdma0Rlc0RbCntl + 0x280);
  std::vector<uint32_t> mqd(sdmaw::kDwords, 0xEEu);
  ArrayView<uint32_t> view(mqd.data(), mqd.size());
  KfdSdmaQueueParams p;
  p.engine = 1;
  p.queue = 1;
  p.ring_address = 0x0000123456789A00ull;
  p.ring_bytes = 16 * 1024;
  p.rptr_address = 0x0000000200000040ull;
  p.doorbell = 0x1F2;
  p.vmid = 10;
  CHECK(kfd_sdma_mqd_init(p, view));
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxRbCntl], 12u << 1 | 10u << 24 | 1u << 12 | 6u << 16);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxRbBase], 0x3456789Au);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxRbBaseHi], 0x12u);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxRbRptrAddrLo], 0x40u);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxRbRptrAddrHi], 2u);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxDoorbell], 0x1F2u);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxVirtualAddr], 0x200u);
  CHECK_EQ(mqd[sdmaw::kSdmaEngineId], 1);
  CHECK_EQ(mqd[sdmaw::kSdmaQueueId], 1);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxRbRptr], 0);
  KfdSdmaQueueParams bad = p;
  bad.queue = 2;
  CHECK(!kfd_sdma_mqd_init(bad, view));
  bad = p;
  bad.ring_bytes = 512;
  CHECK(!kfd_sdma_mqd_init(bad, view));
  bad = p;
  bad.ring_address |= 0x40;
  CHECK(!kfd_sdma_mqd_init(bad, view));

  auto r = [](uint32_t rlc0) { return kfd_sdma_register(1, 1, rlc0); };
  // Not idle: a time-out after 2 s, only RB_CNTL touched.
  gpu.poke(r(reg::kSdma0Rlc0RbCntl), 1);
  const uint64_t before = time.now_us();
  CHECK(kfd_sdma_load(access, view, nullptr) == KfdStatus::Timeout);
  CHECK(time.now_us() - before >= kSdmaRlcIdleTimeoutUs);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0RbCntl)), 0);
  CHECK(gpu.writes_to(r(reg::kSdma0Rlc0Doorbell)).empty());
  // Idle: the five steps.
  gpu.poke(r(reg::kSdma0Rlc0ContextStatus), 1u << 2);
  mqd[sdmaw::kSdmaxRlcxRbRptr] = 0x40;
  const uint32_t wptr = 0x80;
  gpu.clear_log();
  CHECK(kfd_sdma_load(access, view, &wptr) == KfdStatus::Done);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0Doorbell)), 0x1F2u | 1u << 28);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0RbRptr)), 0x40);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0RbWptr)), 0x80);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0RbBase)), 0x3456789Au);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0VirtualAddr)), 0x200u);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0RbCntl)), mqd[sdmaw::kSdmaxRlcxRbCntl] | 1u);
  const auto writes = gpu.writes();
  CHECK(!writes.empty() && writes.back().index == r(reg::kSdma0Rlc0RbCntl));   // the enable last
  CHECK(kfd_sdma_occupied(access, 1, 1));
  CHECK(kfd_sdma_load(access, view, nullptr) == KfdStatus::Done);
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0RbWptr)), 0x40);   // no user pointer: the read pointer
  // Destroy: disabled, doorbell off, read pointer saved.
  gpu.poke(r(reg::kSdma0Rlc0RbRptr), 0x1C0);
  CHECK(kfd_sdma_destroy(access, view) == KfdStatus::Done);
  CHECK(!kfd_sdma_occupied(access, 1, 1));
  CHECK_EQ(gpu.peek(r(reg::kSdma0Rlc0Doorbell)) & (1u << 28), 0);
  CHECK_EQ(mqd[sdmaw::kSdmaxRlcxRbRptr], 0x1C0);
  gpu.poke(r(reg::kSdma0Rlc0ContextStatus), 0);
  CHECK(kfd_sdma_destroy(access, view) == KfdStatus::Timeout);
  // Stoney has one engine.
  FakeAmdPolarisGpu apu_gpu(true);
  AmdPolarisAccess stoney(apu_gpu, time, chip_info(Chip::Stoney));
  CHECK(kfd_sdma_load(stoney, view, nullptr) == KfdStatus::BadArgument);
  std::vector<uint32_t> short_mqd(10);
  CHECK(kfd_sdma_load(access, ArrayView<const uint32_t>(short_mqd.data(), short_mqd.size()), nullptr) == KfdStatus::BadArgument);
}

void test_hqd() {
  for (const Chip chip : {Chip::Polaris10, Chip::Tonga}) {
    Machine m(chip);
    const CpQueueId id{1, 2, 3};
    const uint32_t srbm = AmdPolarisAccess::srbm_value(1, 2, 3, 0);
    std::vector<uint32_t> mqd(kMqdAllocationDwords);
    ArrayView<uint32_t> view(mqd.data(), mqd.size());
    KfdQueueParams p = user_queue();
    p.aql = true;
    CHECK(kfd_mqd_init(chip_info(chip), m.gfx, p, view));
    mqd[word_of(reg::kCpHqdEopRptr)] = 0x80000010u;
    mqd[word_of(reg::kCpHqdEopWptr)] = 0x10;
    mqd[word_of(reg::kCpHqdError)] = 0x77;
    mqd[word_of(reg::kCpHqdPqDoorbellControl)] &= ~(1u << 30);
    const uint32_t wptr = 0x1001;
    m.gpu.poke(reg::kRlcCpSchedulers, 0xAABB00CCu);
    CHECK(kfd_hqd_load(m.access, id, view, &wptr, true, true) == KfdStatus::Done);
    CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdPqBaseHi, srbm), 0x10);
    CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdError, srbm), 0x77);
    CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdPqDoorbellControl, srbm), 0x400u << 2 | 1u << 30);
    // 64 KiB ring: 16384 dwords; the AQL pointer counts 64-byte packets.
    CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdPqWptr, srbm), (0x1001u << 4) & 0x3FFF);
    CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, srbm), 1);
    CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdEopRptr, srbm), chip == Chip::Tonga ? 0 : 0x80000010u);
    CHECK_EQ(m.gpu.peek(reg::kRlcCpSchedulers), 0xAABB00CCu | (1u << 5 | 2u << 3 | 3u | 0x80u) << 8);
    CHECK_EQ(hiq_scheduler_value(0xFFFFFFFFu, CpQueueId{2, 1, 0}), 0xFFFF00FFu | (0x48u | 0x80u) << 8);
    CHECK(kfd_hqd_occupied(m.access, id, p.ring_address));
    CHECK(!kfd_hqd_occupied(m.access, id, p.ring_address + 0x100));
    CHECK(!kfd_hqd_occupied(m.access, CpQueueId{1, 2, 4}, p.ring_address));

    std::vector<HqdRegister> dump(kHqdDumpRegisters);
    CHECK(kfd_hqd_dump(m.access, id, ArrayView<HqdRegister>(dump.data(), dump.size())));
    CHECK_EQ(dump[0].index, reg::kComputeStaticThreadMgmtSe0);
    CHECK_EQ(dump[4].index, reg::kCpMqdBaseAddr);
    CHECK_EQ(dump[57].index, reg::kCpHqdEopDones);
    bool found_active = false;
    for (const HqdRegister& r : dump) found_active |= r.index == reg::kCpHqdActive && r.value == 1;
    CHECK(found_active);
    CHECK(!kfd_hqd_dump(m.access, id, ArrayView<HqdRegister>(dump.data(), 57)));

    // Removal: the IQ timer busy for a while (the workaround waits), then the drain.
    m.gpu.poke_srbm(reg::kCpHqdIqTimer, srbm, 1u << 30);
    const uint64_t before = m.time.now_us();
    CHECK(kfd_hqd_destroy(m.access, id, 1, 100, true) == KfdStatus::Done);
    CHECK(m.time.now_us() - before >= kIqTimerPolls - 1);   // PROCESSING_IQ never cleared: every poll ran
    CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, srbm) & 1, 0);
    CHECK_EQ((m.gpu.peek(reg::kRlcCpSchedulers) >> 8) & 0xFF, 0);
    // Active timer with a long wait time: safe at once.
    CHECK(kfd_hqd_load(m.access, id, view, nullptr, false, false) == KfdStatus::Done);
    m.gpu.poke_srbm(reg::kCpHqdIqTimer, srbm, 1u << 31 | 12);
    const uint64_t quick = m.time.now_us();
    CHECK(kfd_hqd_destroy(m.access, id, 2, 100, false) == KfdStatus::Done);
    CHECK(m.time.now_us() - quick < 100);
    CHECK(m.gpu.writes_to_srbm(reg::kCpHqdDequeueRequest, srbm).back() == 2);
    // A queue that never goes inactive.
    CHECK(kfd_hqd_load(m.access, id, view, nullptr, false, false) == KfdStatus::Done);
    m.gpu.poke_srbm(reg::kCpHqdIqTimer, srbm, 0);
    m.cp_model.dequeue_stuck = true;
    const uint64_t stuck = m.time.now_us();
    CHECK(kfd_hqd_destroy(m.access, id, 1, 5, false) == KfdStatus::Timeout);
    CHECK(m.time.now_us() - stuck >= 5000);
    m.cp_model.dequeue_stuck = false;
    CHECK(kfd_hqd_destroy(m.access, CpQueueId{0, 0, 0}, 1, 5, false) == KfdStatus::BadArgument);
    CHECK(kfd_hqd_destroy(m.access, id, 3, 5, false) == KfdStatus::BadArgument);
    CHECK(kfd_hqd_load(m.access, CpQueueId{1, 4, 0}, view, nullptr, false, false) == KfdStatus::BadArgument);
  }
}

// A user queue whose ring and pointers live in the GART (the model reads them there).
struct UserQueue {
  AmdPolarisGartBuffer memory;
  KfdQueueParams params(uint32_t doorbell) const {
    KfdQueueParams p;
    p.doorbell = doorbell;
    p.ring_address = memory.gpu_address(0);
    p.ring_bytes = 4096;
    p.rptr_address = memory.gpu_address(4096);
    p.wptr_address = memory.gpu_address(4096 + 8);
    p.eop_bytes = 4096;
    return p;
  }
};

void test_scheduler() {
  Machine m(Chip::Polaris10);
  CHECK(m.bring_up());
  AmdPolarisKfdScheduler s(m.arena, m.access, m.gart, m.cp, &m.doorbells, m.gfx);
  CHECK(s.add_process(KfdProcess{}) == KfdStatus::NotRunning);
  CHECK(s.start() == KfdStatus::Done);
  CHECK(s.start() == KfdStatus::Busy);
  // Polaris 10: the kernel rings on MEC1 pipes 0..3 queues 0..1, the KIQ on MEC2 pipe 1 queue 0; the HIQ takes MEC1 pipe 0 queue 2.
  CHECK_EQ(s.hiq().me, 1);
  CHECK_EQ(s.hiq().pipe, 0);
  CHECK_EQ(s.hiq().queue, 2);
  uint64_t expected = ~0ull;
  for (uint32_t pipe = 0; pipe < 4; ++pipe) expected &= ~(3ull << (pipe * 8));
  expected &= ~(1ull << (32 + 8));
  expected &= ~(1ull << 2);
  CHECK_EQ(s.queue_mask(), expected);
  CHECK_EQ(m.cp_model.hws_mask(), expected);
  CHECK_EQ(m.cp_model.hws_vmids(), 0xFF00);
  CHECK_EQ(m.cp_model.hws_set_resources(), 1);
  CHECK_EQ(m.cp_model.query_statuses(), 1);
  CHECK_EQ(m.cp_model.unknown_packets(), 0);
  const uint32_t hiq_srbm = AmdPolarisAccess::srbm_value(1, 0, 2, 0);
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, hiq_srbm), 1);
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdPqControl, hiq_srbm) >> 30, 3);   // PRIV_STATE and KMD_QUEUE
  CHECK_EQ((m.gpu.peek(reg::kRlcCpSchedulers) >> 8) & 0xFF, 0xA2u);

  // A process: a run list of one MAP_PROCESS.
  KfdProcess process;
  process.pasid = 0x21;
  process.page_directory = 0x40000000ull;
  CHECK(s.add_process(process) == KfdStatus::Done);
  CHECK(s.add_process(process) == KfdStatus::Busy);
  KfdProcess bad = process;
  bad.pasid = 0;
  CHECK(s.add_process(bad) == KfdStatus::BadArgument);
  bad.pasid = 0x22;
  bad.page_directory = 0x123;
  CHECK(s.add_process(bad) == KfdStatus::BadArgument);
  auto lists = m.cp_model.run_lists();
  CHECK_EQ(lists.size(), 1);
  CHECK_EQ(lists[0].process_count, 1);
  CHECK_EQ(lists[0].processes.size(), 1);
  CHECK_EQ(lists[0].processes[0].pasid, 0x21);
  CHECK_EQ(lists[0].processes[0].queues, 0);
  CHECK_EQ(lists[0].processes[0].page_table, 0x40000);
  CHECK_EQ(lists[0].processes[0].sh_mem_bases, 0x20002000u);
  CHECK_EQ(lists[0].processes[0].ape1_base, 1);

  // Two queues of that process.
  UserQueue a, b;
  CHECK(a.memory.allocate(m.arena, m.gart, 8192) == VmResult::Done);
  CHECK(b.memory.allocate(m.arena, m.gart, 8192) == VmResult::Done);
  uint32_t qa = 99, qb = 99;
  CHECK(s.add_queue(0x21, a.params(0x40), &qa) == KfdStatus::Done);
  CHECK(s.add_queue(0x21, b.params(0x41), &qb) == KfdStatus::Done);
  CHECK(qa != qb);
  CHECK_EQ(s.queue_count(), 2);
  CHECK(s.add_queue(0x99, a.params(0x42), &qa) == KfdStatus::BadArgument);   // no such process
  KfdQueueParams bad_queue = a.params(0x42);
  bad_queue.ring_bytes = 100;
  uint32_t unused = 0;
  CHECK(s.add_queue(0x21, bad_queue, &unused) == KfdStatus::BadArgument);
  lists = m.cp_model.run_lists();
  CHECK_EQ(lists.size(), 3);
  CHECK_EQ(lists.back().processes[0].queues, 2);
  CHECK(lists.back().doorbells == (std::vector<uint32_t>{0x40, 0x41}));
  CHECK_EQ(m.cp_model.bad_mqds(), 0);
  // Every list after the first preempts the one before it (UNMAP_QUEUES, all queues).
  const auto selects = m.cp_model.unmap_selects();
  CHECK_EQ(std::count(selects.begin(), selects.end(), 2u), 2);
  // The mapped queue runs: a write of its doorbell executes its ring.
  CHECK(s.remove_queue(qa) == KfdStatus::Done);
  CHECK(s.remove_queue(qa) == KfdStatus::BadArgument);
  lists = m.cp_model.run_lists();
  CHECK(lists.back().doorbells == std::vector<uint32_t>{0x41});
  CHECK_EQ(s.queue_count(), 1);

  // A second process; removing the first takes its queue with it.
  KfdProcess second;
  second.pasid = 0x30;
  second.coherent = false;
  CHECK(s.add_process(second) == KfdStatus::Done);
  CHECK_EQ(s.process_count(), 2);
  lists = m.cp_model.run_lists();
  CHECK_EQ(lists.back().process_count, 2);
  CHECK_EQ(lists.back().processes[1].sh_mem_config, kfd_sh_mem_config(false));
  CHECK(s.remove_process(0x21) == KfdStatus::Done);
  CHECK(s.remove_process(0x21) == KfdStatus::BadArgument);
  CHECK_EQ(s.queue_count(), 0);
  CHECK_EQ(s.process_count(), 1);
  lists = m.cp_model.run_lists();
  CHECK_EQ(lists.back().processes.size(), 1);
  CHECK_EQ(lists.back().processes[0].pasid, 0x30);

  // A lost fence: the change fails and is undone.
  const uint64_t sent = s.run_lists_sent();
  m.cp_model.drop_fences = true;
  CHECK(s.add_process(process) == KfdStatus::Timeout);
  CHECK_EQ(s.process_count(), 1);
  CHECK(s.add_queue(0x30, a.params(0x50), &qa) == KfdStatus::Timeout);
  CHECK_EQ(s.queue_count(), 0);
  m.cp_model.drop_fences = false;
  CHECK_EQ(s.run_lists_sent(), sent);
  // Out of memory for a queue.
  m.arena.fail_after(0);
  CHECK(s.add_queue(0x30, a.params(0x50), &qa) == KfdStatus::OutOfMemory);
  m.arena.clear_failures();
  // The process limit.
  for (uint32_t i = 1; i < kKfdMaxProcesses; ++i) {
    KfdProcess p;
    p.pasid = 0x100 + i;
    CHECK(s.add_process(p) == KfdStatus::Done);
  }
  KfdProcess extra;
  extra.pasid = 0x200;
  CHECK(s.add_process(extra) == KfdStatus::NoQueue);
  CHECK_EQ(m.cp_model.run_lists().back().process_count, kKfdMaxProcesses);

  // Stop: all queues preempted, the HIQ drained and its scheduler field cleared; nothing left allocated but the test's buffers.
  s.stop();
  CHECK(!s.running());
  CHECK_EQ(m.gpu.peek_srbm(reg::kCpHqdActive, hiq_srbm) & 1, 0);
  CHECK_EQ((m.gpu.peek(reg::kRlcCpSchedulers) >> 8) & 0xFF, 0);
  CHECK(s.add_process(extra) == KfdStatus::NotRunning);
  s.stop();
  CHECK(m.cp_model.unknown_packets() == 0);
  // Started again.
  CHECK(s.start() == KfdStatus::Done);
  s.stop();
}

void test_scheduler_failures() {
  {
    // No CP running.
    Machine m(Chip::Polaris10);
    AmdPolarisKfdScheduler s(m.arena, m.access, m.gart, m.cp, &m.doorbells, m.gfx);
    CHECK(s.start() == KfdStatus::NotRunning);
  }
  {
    Machine m(Chip::Stoney);
    CHECK(m.bring_up());
    AmdPolarisKfdScheduler s(m.arena, m.access, m.gart, m.cp, &m.doorbells, m.gfx);
    CHECK(s.start() == KfdStatus::Unsupported);
  }
  {
    Machine m(Chip::Polaris11);
    CHECK(m.bring_up());
    AmdPolarisKfdScheduler s(m.arena, m.access, m.gart, m.cp, &m.doorbells, m.gfx);
    CHECK(s.start(true) == KfdStatus::Unsupported);   // Polaris 11 under SR-IOV
    // Every allocation failing in turn: nothing kept.
    for (uint32_t n = 0; n < 2; ++n) {
      const uint64_t live = m.arena.live_device_allocations();
      m.arena.fail_after(n);
      CHECK(s.start() == KfdStatus::OutOfMemory);
      m.arena.clear_failures();
      CHECK_EQ(m.arena.live_device_allocations(), live);
    }
    // The HIQ never answers: Timeout, the HIQ taken down.
    m.cp_model.drop_fences = true;
    CHECK(s.start() == KfdStatus::Timeout);
    CHECK(!s.running());
    m.cp_model.drop_fences = false;
    CHECK(s.start() == KfdStatus::Done);
  }
}

void test_scheduler_threads() {
  Machine m(Chip::Polaris10);
  CHECK(m.bring_up());
  AmdPolarisKfdScheduler s(m.arena, m.access, m.gart, m.cp, &m.doorbells, m.gfx);
  CHECK(s.start() == KfdStatus::Done);
  KfdProcess p;
  p.pasid = 5;
  CHECK(s.add_process(p) == KfdStatus::Done);
  constexpr uint32_t kThreads = 4, kEach = 6;
  std::vector<UserQueue> rings(kThreads);
  for (UserQueue& q : rings) CHECK(q.memory.allocate(m.arena, m.gart, 8192) == VmResult::Done);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        uint32_t id = 0;
        if (s.add_queue(5, rings[t].params(0x100 + t * 16 + i), &id) != KfdStatus::Done) {
          ++g_failed;
          continue;
        }
        if (i % 2 == 1 && s.remove_queue(id) != KfdStatus::Done) ++g_failed;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(s.queue_count(), kThreads * kEach / 2);
  const auto lists = m.cp_model.run_lists();
  CHECK_EQ(lists.back().doorbells.size(), kThreads * kEach / 2);
  CHECK_EQ(m.cp_model.bad_mqds(), 0);
  s.stop();
}

}  // namespace

int main() {
  test_support();
  test_packets();
  test_mqd();
  test_cwsr_sizes();
  test_apertures();
  test_sdma();
  test_hqd();
  test_scheduler();
  test_scheduler_failures();
  test_scheduler_threads();
  if (g_failed != 0) {
    printf("AmdPolarisKfdTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisKfdTest: all passed\n");
  return 0;
}
