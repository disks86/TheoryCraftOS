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

// Host test of the MES block of the GC 11 bring-up (AmdNavi3xMesBlock; Navi3x.md 7.1 step 10, 7.5 for the scheduler pipe, 10.2, 10.4):
// run through AmdCore's sequencer after the real GMC and GC blocks on a Navi 31 register model, with the GC 11 CP model
// (tests/FakeAmdNavi3xCp.hpp) on the KIQ and the kernel rings and AmdgpuCore's MES model (tests/FakeAmdCoreMes.hpp) on the scheduler
// pipe's doorbell. The MES model takes its ring and read-pointer address from the MQD each time the KIQ maps the queue, as the
// firmware does. Checked: the memory layout, the MQD, the KIQ's MAP_QUEUES (ME 2, engine 5, doorbell 0x00B), the version word, the
// SET_HW_RESOURCES / _1 / QUERY_MES_STATUS frames with the block's addresses and discovery's bases, commands afterwards (from several
// threads), suspend (UNMAP_QUEUES engine 5) and resume (the queue mapped again, the scheduler context zeroed again, the frames sent
// again), teardown with everything given back; the legacy KIQ (the block enables pipe 0 itself and halts it); old firmware without
// SET_HW_RESOURCES_1; firmware-kept contexts; the event log with either KIQ; every refusal, a failing and a hung MES, a stalled KIQ,
// no write-back slot, full GTT memory, and allocation failure at every index.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdCoreMes.hpp"
#include "FakeAmdNavi3xCp.hpp"
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMesBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqdLayout.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using amdcoretest::FakeAmdCoreMes;
using drivertest::DmaArena;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gcr = hardware::amd_navi3x::reg::gc;
namespace hub = hardware::amd_navi3x::reg::hub;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMmBases[2] = {0x1A000, 0x1B000};
constexpr uint32_t kGcBases[6] = {0x1260, 0xA000, 0x1C000, 0x2402C00, 0x7, 0x99};
constexpr uint32_t kOsssysBases[1] = {0x4280};
constexpr uint64_t kVisible = 16ull << 20;
constexpr reg::GcHeader kHeader = reg::GcHeader::Gc1100;
constexpr uint32_t kSchedulerSlot = 0x16;   // doorbell 0x00B as a 32-bit slot

constexpr uint32_t version(uint32_t api, uint32_t firmware) { return api << 12 | firmware; }

template <class R> uint64_t at() { return reg::gc_byte(R::at(kHeader)); }

struct Hdp final : IHdpFlush {
  bool flush_hdp() override { return true; }
};

struct Device;

struct Platform final : amd_core::IBringUpPlatform, IIhWritebackSource {
  explicit Platform(Device& d) : device(d) {}
  Device& device;
  GttBuffer wb_buffer;
  Optional<amd_core::AmdCoreWriteback> wb;
  amd_core::AmdCoreWriteback* ih_writeback() override { return wb.get(); }
  bool allocate_mc_scratch_page() override { return true; }
  bool after_gmc_hw_init() override;
  bool create_ib_pools() override;
  bool allocate_firmware_buffer() override { return true; }
  bool load_smu_firmware() override { return true; }
  bool finish_init() override { return true; }
  bool record_reset_magic() override { return true; }
  bool restore_partition_mode() override { return true; }
  void undo_gmc_steps() override;
};

struct Device {
  explicit Device(bool mes_kiq_file = true, uint32_t mes_version = version(1, 0x60))
      : nbio(nbio_mmio, NbioModel::kNbio43, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6)) {
    CHECK(nbio.configure_indirect() == NbioStatus::kOk);
    gmc_config.chip = &chip;
    gmc_config.gc = {11, 0, 0};
    gmc_config.vram_mib = 16384;
    gmc_config.plan.gc = {11, 0, 0};
    gmc_config.vram_cpu = ByteView(vram.data(), vram.size());
    gmc_config.reserved_bytes = 0x300000;
    hub_regs.poke(mm_at(hub::kMmhub3_0_0.fb_location_base), 0x00008000);
    hub_regs.poke(mm_at(hub::kMmhub3_0_0.fb_offset), 0);
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      hub_regs.poke(mm_at(hub::kMmhub3_0_0.eng0_ack, e * mmhub.engine_stride()), 0xFFFF);
      if (hub::kMmhub3_0_0.eng0_sem.present) {
        hub_regs.define(mm_at(hub::kMmhub3_0_0.eng0_sem, e * mmhub.engine_stride())).on_read([](uint64_t) -> uint64_t { return 1; });
      }
    }
    gc_regs.poke(at<gcr::RlcRlcsBootloadStatus>(), 0x80000000);
    gc_regs.poke(at<gcr::GbAddrConfig>(), 0x00000544);
    gc_regs.define(at<gcr::RlcSafeMode>()).self_clearing(1);
    gc_regs.poke(at<gcr::CpMesGp3Lo>(), mes_version);
    const hub::HubTable& t = gfxhub_table(kHeader);
    AmdNavi3xHub probe(gc_regs, t, HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2));
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      gc_regs.poke(gfx_at(t.eng0_ack, e * probe.engine_stride()), 0xFFFF);
      if (t.eng0_sem.present) gc_regs.poke(gfx_at(t.eng0_sem, e * probe.engine_stride()), 1);
    }
    gc_regs.define(at<gcr::CpHqdDequeueRequest>()).on_write([this](uint64_t v) {
      if (v != 0) gc_regs.poke(at<gcr::CpHqdActive>(), 0);
    });
    firmware.cp = CpArchitecture::kRs64;
    firmware.pfp.start_address = 0x10000;
    firmware.mec.start_address = 0x30000;
    firmware.mes_scheduler.start_address = 0x100000;
    firmware.mes_kiq.start_address = 0x140000;
    firmware.has_mes_kiq = mes_kiq_file;
    gc_config.chip = &chip;
    gc_config.gc = {11, 0, 0};
    gc_config.firmware = &firmware;
    gc_config.limits = GcLimits{6, 2, 4, 10};
    gc_config.sdma_instances = 2;
    gc_config.compute_rings = 2;
    gc_config.ring_test_timeout_us = 200;
    gc_config.doorbells = &doorbells;
    gc_config.nbio = &nbio;
    mes_config.chip = &chip;
    mes_config.gc = {11, 0, 0};
    mes_config.sdma_instances = 2;
    mes_config.gc_bases = ArrayView<const uint32_t>(kGcBases, 6);
    mes_config.mmhub_bases = ArrayView<const uint32_t>(kMmBases, 2);
    mes_config.osssys_bases = ArrayView<const uint32_t>(kOsssysBases, 1);
    mes_config.doorbells = &doorbells;
    // The MES model: when its doorbell rings after a new mapping of the scheduler queue, it reloads the queue from the MQD.
    doorbells.define(uint64_t{kSchedulerSlot} * 4).width(8).on_write([this](uint64_t value) { ring_mes(value); });
  }
  static uint64_t mm_at(hub::HubReg r, uint32_t extra = 0) { return (uint64_t{kMmBases[r.segment]} + r.index + extra) * 4; }
  static uint64_t gfx_at(hub::HubReg r, uint32_t extra = 0) { return (uint64_t{reg::kGcSegmentBase[r.segment]} + r.index + extra) * 4; }

  // MAP_QUEUES / UNMAP_QUEUES packets of the KIQ for the MES scheduler queue (engine select 5).
  std::vector<std::vector<uint32_t>> kiq_mes_packets(uint32_t opcode) const {
    std::vector<std::vector<uint32_t>> out;
    if (cps.empty()) return out;
    for (const auto& p : cps[0]->packets_of(opcode))
      if (p.size() > 1 && ((p[1] >> 26) & 7) == 5) out.push_back(p);
    return out;
  }
  void ring_mes(uint64_t wptr) {
    const size_t maps = kiq_mes_packets(0xA2).size();
    if (maps != mes_maps_seen) {
      mes_maps_seen = maps;
      const ArrayView<uint32_t> m = mesb.mqd();
      const uint64_t base = (uint64_t{m[mqd::compute::kCpHqdPqBaseLo]} | uint64_t{m[mqd::compute::kCpHqdPqBaseHi]} << 32) << 8;
      const uint32_t words = 2u << (m[mqd::compute::kCpHqdPqControl] & 0x3F);
      const uint64_t rptr = uint64_t{m[mqd::compute::kCpHqdPqRptrReportAddrLo]} | uint64_t{m[mqd::compute::kCpHqdPqRptrReportAddrHi]} << 32;
      mes.attach_ring(base, words, rptr);
    }
    mes.doorbell(wptr);
  }
  void attach_cps() {
    cps.clear();
    if (!platform.wb.has_value()) return;
    amd_core::AmdCoreWriteback& w = *platform.wb;
    ArrayView<uint32_t> wb_words;
    CHECK(platform.wb_buffer.cpu.try_cast<uint32_t>(&wb_words));
    auto attach = [&](ArrayView<uint32_t> ring, uint32_t doorbell_slot) {
      cps.push_back(std::make_unique<FakeAmdNavi3xCp>(gc_regs, doorbells, doorbell_slot, ring, wb_words, w.gpu_address(0),
                                                       ArrayView<uint32_t>(ib.data(), ib.size()), 0x0000900000000000ull));
    };
    attach(gcb.kiq_ring_memory(), gcb.kiq_doorbell_slot());
    for (uint32_t i = 0; i < gcb.ring_count(); ++i) attach(gcb.ring_memory(i), doorbell::slot(gcb.host_ring(i)->slot.doorbell_index));
    // The MES model reads and writes the write-back page and the block's own memory.
    mes.map(w.gpu_address(0), wb_words.data(), wb_words.size());
    ArrayView<uint32_t> mes_words;
    if (mesb.memory().valid() && mesb.memory().cpu.try_cast<uint32_t>(&mes_words)) mes.map(mesb.memory().gpu, mes_words.data(), mes_words.size());
  }
  void restart_cps() {
    for (auto& cp : cps) cp->restart();
  }
  FakeAmdNavi3xCp& cp(uint32_t i) { return *cps[i]; }
  // Run the software stages and the GC's hardware init by hand (the GMC steps and the CP models in between).
  bool up_to_gc() {
    return gmc.sw_init() && gmc.hw_init() && platform.after_gmc_hw_init() && gcb.sw_init() && mesb.sw_init() && (attach_cps(), true) &&
           gcb.hw_init();
  }
  void down_from_gc() {
    mesb.hw_fini();
    mesb.sw_fini();
    gcb.hw_fini();
    gcb.sw_fini();
    gmc.hw_fini();
    platform.undo_gmc_steps();
    gmc.sw_fini();
  }

  const ChipInfo& chip = chip_info(Chip::kNavi31);
  FakeAmdNavi3xNbio nbio_fake{NbioModel::kNbio43};
  FakeDriverTime time;
  amd_core::AmdCoreMmio nbio_mmio{nbio_fake.bar, time};
  AmdNavi3xNbio nbio;
  RegisterModel hub_regs{"mmhub", 0x100000};
  AmdNavi3xHub mmhub{hub_regs, hub::kMmhub3_0_0, HubKind::kMm, ArrayView<const uint32_t>(kMmBases, 2)};
  RegisterModel gc_regs{"gc", 0x100000};
  amd_core::AmdCoreMmio gc_mmio{gc_regs, time};
  RegisterModel doorbells{"doorbells", 0x4000};
  DmaArena arena;
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVisible, 0x55);
  std::vector<uint32_t> ib = std::vector<uint32_t>(64, 0);
  AmdNavi3xMemory memory{arena};
  Hdp hdp;
  GmcBlockConfig gmc_config;
  Gc11Firmware firmware;
  GcBlockConfig gc_config;
  MesBlockConfig mes_config;
  AmdNavi3xGmcBlock gmc{mmhub, memory, hdp, time, gmc_config};
  Platform platform{*this};
  AmdNavi3xGcBlock gcb{gc_regs, gc_mmio, memory, gmc, platform, hdp, time, arena, gc_config};
  AmdNavi3xMesBlock mesb{gcb, gc_mmio, memory, platform, time, arena, mes_config};
  FakeAmdCoreMes mes{gc_regs, false};
  size_t mes_maps_seen = 0;
  std::vector<std::unique_ptr<FakeAmdNavi3xCp>> cps;
  amd_core::IAmdBlock* list[3] = {&gmc, &gcb, &mesb};
  amd_core::AmdCoreBringUp bringup{ArrayView<amd_core::IAmdBlock* const>(list, 3), platform, true, false};
};

bool Platform::after_gmc_hw_init() {
  if (device.memory.allocate(amd_core::AmdCoreWriteback::kWords * 4, &wb_buffer) != MemoryStatus::kOk) return false;
  ArrayView<uint32_t> words;
  if (!wb_buffer.cpu.try_cast<uint32_t>(&words)) return false;
  return wb.emplace(words, wb_buffer.gpu).valid();
}

bool Platform::create_ib_pools() {
  device.attach_cps();
  return true;
}

void Platform::undo_gmc_steps() {
  wb.reset();
  if (wb_buffer.valid()) (void)device.memory.release(wb_buffer);
  wb_buffer = GttBuffer{};
}

uint32_t field(uint32_t value, uint32_t low, uint32_t bits) { return (value >> low) & ((1u << bits) - 1); }
uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

void check_released(Device& d, int line) {
  const bool ok = d.mesb.mes() == nullptr && d.mesb.ring() == nullptr && !d.mesb.memory().valid() && !d.mesb.running() &&
                  d.gcb.kiq_ring() == nullptr && !d.gcb.queue_memory().valid() && d.arena.live_device_allocations() == 0;
  if (!ok) {
    printf("FAILED line %d: MES block not released\n", line);
    ++g_failed;
  }
}

void print_failure(Device& d, const amd_core::BringUpResult& r) {
  printf("  (stage %d block %d, mes %s, queue %s, gc %s, model '%s')\n", static_cast<int>(r.stage), r.block,
         mes_block_status_name(d.mesb.status()), queue_status_name(d.mesb.queue_status()), gc_block_status_name(d.gcb.status()),
         d.mes.error.c_str());
}

// The scheduler-start frames of one run, from the first command at `from`.
void check_start_frames(Device& d, size_t from, bool with_1, int line) {
  const auto cmds = d.mes.commands();
  const size_t want = with_1 ? 3 : 2;
  bool ok = cmds.size() >= from + want && cmds[from].opcode == 0 && cmds[from + want - 1].opcode == 11;
  if (ok && with_1) ok = cmds[from + 1].opcode == 19 && cmds[from + 1].qword(0x34) == d.mesb.resource_page_gpu();
  if (ok) {
    const auto& f = cmds[from];
    // SET_HW_RESOURCES (Navi3x.MesApi.md offsets): the VMIDs the kernel does not keep, GDS 0x1000, the compute HQDs past the kernel's
    // first queue on each of the 4 pipes (2 rings over 4 pipes), SDMA queues 2 to 7 on both instances, the aggregated doorbells of
    // the page at slot 0x800, the block's two pages, discovery's first five segment bases.
    ok = f.dword(0x04) == 0xFF00 && f.dword(0x08) == 0xFF00 && f.dword(0x0C) == 0x1000 && f.dword(0x10) == 0;
    for (uint32_t p = 0; p < 8; ++p) ok &= f.dword(0x14 + 4 * p) == (p < 4 ? 0xEu : 0u);
    ok &= f.dword(0x3C) == 0xFC && f.dword(0x40) == 0xFC;
    for (uint32_t l = 0; l < 5; ++l) ok &= f.dword(0x44 + 4 * l) == kMesDoorbellPageSlot + 2 * l;
    ok &= f.qword(0x58) == d.mesb.scheduler_context_gpu() && f.qword(0x60) == d.mesb.query_fence_gpu();
    ok &= f.dword(0x68) == 0x1260 && f.dword(0x78) == 0x7 && f.dword(0x7C) == 0 && f.dword(0x88) == 0x1A000 && f.dword(0x8C) == 0x1B000 &&
          f.dword(0xA8) == 0x4280;
  }
  if (!ok) {
    printf("FAILED line %d: scheduler start frames (%zu commands)\n", line, cmds.size());
    ++g_failed;
  }
}

void test_bring_up() {
  Device d;
  const amd_core::BringUpResult r = d.bringup.init();
  CHECK(r.ok && d.mesb.running() && d.mesb.status() == MesBlockStatus::kOk && d.gcb.mes_kiq());
  if (!r.ok) {
    print_failure(d, r);
    return;
  }
  // Memory: the 32 KiB ring, the MQD page, the EOP buffer (in its own page), the scheduler context, the query fence and the resource
  // pages; no event log.
  const uint64_t base = d.mesb.memory().gpu;
  CHECK(d.mesb.memory().cpu.size() == 32768 + 5 * 4096 && d.mesb.ring()->size_words() == 8192 && d.mesb.ring()->gpu_address() == base);
  CHECK(d.mesb.mqd_gpu() == base + 32768 && d.mesb.eop_gpu() == base + 36864 && d.mesb.scheduler_context_gpu() == base + 40960 &&
        d.mesb.query_fence_gpu() == base + 45056 && d.mesb.resource_page_gpu() == base + 49152);
  // 7.5 step 3: the MES-pipe MQD (doorbell 0x00B, active, NO_UPDATE_RPTR, RPTR_BLOCK_SIZE 0) over the ring and the write-back slots.
  const ArrayView<uint32_t> m = d.mesb.mqd();
  amd_core::AmdCoreRing& ring = *d.mesb.ring();
  CHECK(field(m[mqd::compute::kCpHqdPqDoorbellControl], 2, 26) == kSchedulerSlot && m[mqd::compute::kCpHqdActive] == 1);
  using Pq = gcr::CpHqdPqControl;
  CHECK(Pq::kRptrBlockSize.take(m[mqd::compute::kCpHqdPqControl]) == 0 && Pq::kNoUpdateRptr.take(m[mqd::compute::kCpHqdPqControl]) == 1);
  CHECK(Pq::kQueueSize.take(m[mqd::compute::kCpHqdPqControl]) == 12);   // log2(32768 / 4) - 1
  CHECK(m[mqd::compute::kCpHqdPqBaseLo] == lo(base >> 8) && m[mqd::compute::kCpHqdPqWptrPollAddrLo] == lo(ring.slot_address(ring.wptr_slot())));
  // 10.4: MAP_QUEUES on the KIQ: ME 2, engine select 5, pipe 0, queue 0, the doorbell, the MQD and the write-pointer shadow.
  const auto maps = d.kiq_mes_packets(0xA2);
  CHECK(maps.size() == 1 && d.cp(0).packets_of(0xA2).size() == 4);
  if (maps.size() == 1) {
    const auto& p = maps[0];
    CHECK(field(p[1], 18, 3) == 2 && field(p[1], 16, 2) == 0 && field(p[1], 13, 3) == 0 && field(p[1], 29, 3) == 1);
    CHECK(p[2] == kSchedulerSlot << 2 && p[3] == lo(d.mesb.mqd_gpu()) && p[4] == hi(d.mesb.mqd_gpu()));
    CHECK(p[5] == lo(ring.slot_address(ring.wptr_slot())) && p[6] == hi(ring.slot_address(ring.wptr_slot())));
  }
  // 7.5 steps 5 and 6: the version word, then SET_HW_RESOURCES, SET_HW_RESOURCES_1 (firmware 0x60 >= 0x52), QUERY_MES_STATUS.
  CHECK(d.mesb.version_word() == version(1, 0x60) && d.mesb.mes()->features().set_hw_resources_1 && d.mesb.mes()->features().map_legacy_queues);
  CHECK(d.mesb.scheduler_state().hw_resources_1_sent && !d.mesb.scheduler_state().context_sizes_known && d.mes.error.empty());
  CHECK(d.mes.commands().size() == 3);
  check_start_frames(d, 0, true, __LINE__);
  CHECK(d.mesb.ring()->ready() && d.cp(0).bad == 0 && d.gc_regs.violations().empty());
  // The KIQ pipe and the scheduler pipe both run (the GC step started both); the MES block wrote no CP_MES_CNTL of its own.
  CHECK(d.gc_regs.peek(at<gcr::CpMesCntl>()) == (1u << 26 | 1u << 27) && d.gc_regs.writes_to(at<gcr::CpMesCntl>()).size() == 2);

  // The pipe takes commands afterwards, from several threads at once (the pipe's lock keeps the frames whole).
  std::vector<std::thread> threads;
  int failures = 0;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&d, &failures] {
      for (int i = 0; i < 8; ++i) {
        if (d.mesb.mes()->query_status() != amd_core::MesStatus::kOk) __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(failures == 0 && d.mes.commands().size() == 3 + 32 && d.mes.error.empty());

  CHECK(d.bringup.late_init(false).ok && d.mesb.running());

  // Suspend: the scheduler queue preempted through the KIQ before the GC block unmaps its rings; the MES objects are gone.
  CHECK(d.bringup.suspend().ok && !d.mesb.running() && d.mesb.mes() == nullptr && d.mesb.ring() == nullptr);
  const auto unmaps = d.kiq_mes_packets(0xA3);
  CHECK(unmaps.size() == 1 && d.cp(0).packets_of(0xA3).size() == 4);
  if (unmaps.size() == 1) CHECK(field(unmaps[0][1], 0, 2) == 0 && unmaps[0][2] == kSchedulerSlot << 2);
  // Resume: the scheduler context is zeroed again, the queue mapped again (the model reloads it from the MQD at pointer 0), the
  // frames sent again.
  ByteView context;
  CHECK(d.mesb.memory().cpu.try_subview(d.mesb.scheduler_context_gpu() - base, 4096, &context));
  context.fill(0xAB);
  d.restart_cps();
  CHECK(d.bringup.resume().ok && d.mesb.running() && d.mesb.ring()->ready());
  bool zeroed = true;
  for (uint8_t b : context) zeroed &= b == 0;
  CHECK(zeroed && d.kiq_mes_packets(0xA2).size() == 2 && d.mes.error.empty());
  check_start_frames(d, 35, true, __LINE__);
  CHECK(d.mesb.mes()->query_status() == amd_core::MesStatus::kOk);

  d.bringup.fini();
  check_released(d, __LINE__);
  CHECK(d.kiq_mes_packets(0xA3).size() == 2 && !d.memory.ready());
  CHECK(strcmp(mes_block_status_name(MesBlockStatus::kScheduler), "MES scheduler start failed") == 0);
}

void test_legacy_kiq() {
  Device d(false);   // no `_mes1.bin`: the legacy KIQ on ME 1, the scheduler pipe started by the MES block
  const amd_core::BringUpResult r = d.bringup.init();
  CHECK(r.ok && !d.gcb.mes_kiq() && d.mesb.running());
  if (!r.ok) print_failure(d, r);
  // 7.5 step 2 for pipe 0 only: its program counter, then CP_MES_CNTL = PIPE0_ACTIVE.
  CHECK(d.gc_regs.wrote_in_order({{at<gcr::CpMesPrgrmCntrStart>(), 0x100000 >> 2}, {at<gcr::CpMesCntl>(), 1u << 26}}));
  CHECK(d.gc_regs.peek(at<gcr::CpMesCntl>()) == 1u << 26 && d.kiq_mes_packets(0xA2).size() == 1);
  check_start_frames(d, 0, true, __LINE__);
  // Teardown: the queue unmapped, then the pipe halted by the block that started it.
  d.bringup.fini();
  check_released(d, __LINE__);
  CHECK(d.kiq_mes_packets(0xA3).size() == 1 && (d.gc_regs.peek(at<gcr::CpMesCntl>()) & (1u << 30)) != 0);
}

void test_firmware_versions() {
  {  // Before 0x52: no SET_HW_RESOURCES_1.
    Device d(true, version(1, 0x51));
    CHECK(d.bringup.init().ok && !d.mesb.scheduler_state().hw_resources_1_sent && d.mes.commands().size() == 2);
    check_start_frames(d, 0, false, __LINE__);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  {  // Firmware-kept contexts: use_rs64mem_for_proc_gang_ctx and the array sizes read.
    Device d;
    d.mes_config.firmware_contexts = true;
    d.mes.process_array_size = 64;
    d.mes.gang_array_size = 256;
    CHECK(d.bringup.init().ok);
    const MesSchedulerState& s = d.mesb.scheduler_state();
    CHECK(s.context_sizes_known && s.process_contexts == 64 && s.gang_contexts == 256 && d.mesb.hw_resources().use_rs64mem_for_proc_gang_ctx);
    const auto cmds = d.mes.commands();
    CHECK(cmds.size() == 4 && cmds[3].opcode == 11 && field(cmds[0].dword(0xD8), 14, 1) == 1);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  {  // Process isolation.
    Device d;
    d.mes_config.limit_single_process = true;
    CHECK(d.bringup.init().ok && d.mesb.hw_resources().limit_single_process);
    d.bringup.fini();
  }
}

// 16.5 `amdgpu_user_queue` = 2: the GC block keeps one gfx ring and no compute ring, and SET_HW_RESOURCES gives the MES every VMID but
// the GART's 0 on both hubs (9.1) and every HQD of each compute pipe (10.2: no kernel compute ring to keep back).
void test_kernel_queues_disabled() {
  Device d;
  d.gc_config.kernel_queues_disabled = true;
  d.mes_config.kernel_queues_disabled = true;
  const amd_core::BringUpResult r = d.bringup.init();
  CHECK(r.ok && d.mesb.running() && d.gcb.ring_count() == 1 && d.gcb.topology().compute_rings == 0);
  if (!r.ok) print_failure(d, r);
  const amd_core::MesHwResources& res = d.mesb.hw_resources();
  CHECK(res.vmid_mask_gfxhub == 0xFFFE && res.vmid_mask_mmhub == 0xFFFE);
  const uint32_t all = (1u << d.chip.compute_queues_per_pipe) - 1;
  for (uint32_t p = 0; p < 8; ++p) CHECK(res.compute_hqd_mask[p] == (p < d.chip.compute_pipes ? all : 0u));
  const auto cmds = d.mes.commands();
  CHECK(!cmds.empty() && cmds[0].opcode == 0 && cmds[0].dword(0x04) == 0xFFFE && cmds[0].dword(0x08) == 0xFFFE && cmds[0].dword(0x14) == all);
  d.bringup.fini();
  check_released(d, __LINE__);
  // The MES block alone (kernel compute rings kept by the GC block): only the VMIDs change.
  Device e;
  e.mes_config.kernel_queues_disabled = true;
  CHECK(e.bringup.init().ok && e.mesb.hw_resources().vmid_mask_gfxhub == 0xFFFE && e.mesb.hw_resources().compute_hqd_mask[0] == 0xE);
  e.bringup.fini();
  check_released(e, __LINE__);
}

void test_event_log() {
  for (bool mes_kiq : {true, false}) {
    Device d(mes_kiq);
    d.mes_config.event_log_bytes = 0x4000;
    CHECK(d.bringup.init().ok);
    const MesEventLog& log = d.mesb.event_log();
    CHECK(log.bytes == 0x4000 && log.gpu == d.mesb.resource_page_gpu() + 4096 && d.mesb.memory().cpu.size() == 32768 + 5 * 4096 + 0x4000);
    // 7.5 step 2.1 (by the GC step with the MES KIQ, by this block otherwise): CP_MES_MSCRATCH = log address + log size.
    CHECK(d.gc_regs.peek(at<gcr::CpMesMscratchLo>()) == lo(log.gpu + 0x4000) && d.gc_regs.peek(at<gcr::CpMesMscratchHi>()) == hi(log.gpu + 0x4000));
    // SET_HW_RESOURCES: logging on with the buffer, disable_mes_log 0.
    const amd_core::MesHwResources& res = d.mesb.hw_resources();
    CHECK(res.event_logging && res.event_log_address == log.gpu && !res.disable_mes_log);
    const auto cmds = d.mes.commands();
    CHECK(!cmds.empty() && field(cmds[0].dword(0xD8), 2, 1) == 0 && field(cmds[0].dword(0xD8), 9, 1) == 1 && cmds[0].qword(0xE8) == log.gpu);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
}

void test_failures() {
  {  // SET_HW_RESOURCES fails: the block undoes its map (UNMAP_QUEUES engine 5) and the sequencer tears the GC down.
    Device d;
    d.mes.fail_opcodes.insert(0);
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kHwInitPhase2 && r.block == 2 && d.mesb.status() == MesBlockStatus::kScheduler);
    CHECK(d.mesb.queue_status() == QueueStatus::kMesFailed && d.mesb.scheduler_state().mes_status == amd_core::MesStatus::kFailed);
    CHECK(d.kiq_mes_packets(0xA3).size() == 1 && d.mesb.mes() == nullptr);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  {  // SET_HW_RESOURCES_1 fails.
    Device d;
    d.mes.fail_opcodes.insert(19);
    CHECK(!d.bringup.init().ok && d.mesb.status() == MesBlockStatus::kScheduler && d.mes.commands().size() == 2);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  {  // A MES that never answers: the first frame times out.
    Device d;
    d.mes.hung = true;
    CHECK(!d.bringup.init().ok && d.mesb.status() == MesBlockStatus::kScheduler);
    CHECK(d.mesb.scheduler_state().mes_status == amd_core::MesStatus::kTimeout);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  {  // The legacy KIQ with a failing MES: the pipe this block started is halted again.
    Device d(false);
    d.mes.fail_opcodes.insert(11);
    CHECK(!d.bringup.init().ok && d.mesb.status() == MesBlockStatus::kScheduler);
    CHECK((d.gc_regs.peek(at<gcr::CpMesCntl>()) & (1u << 30)) != 0);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  {  // A KIQ that stops answering after the GC step: MAP_QUEUES times out.
    Device d;
    CHECK(d.up_to_gc());
    d.cp(0).stalled = true;
    CHECK(!d.mesb.hw_init() && d.mesb.status() == MesBlockStatus::kMap && d.mesb.queue_status() == QueueStatus::kKiqFailed);
    CHECK(d.mesb.mes() == nullptr && d.mesb.ring() == nullptr && d.mes.frames.empty());
    // The stages after a failed hardware init refuse.
    CHECK(!d.mesb.suspend() && d.mesb.status() == MesBlockStatus::kNotReady && !d.mesb.resume());
    d.cp(0).stalled = false;
    d.down_from_gc();
    check_released(d, __LINE__);
  }
  {  // No free write-back slot for the ring: refused with every slot given back.
    Device d;
    CHECK(d.up_to_gc());
    const uint32_t used = d.platform.wb->used();
    std::vector<uint32_t> held;
    while (true) {
      const Optional<uint32_t> s = d.platform.wb->allocate();
      if (!s.has_value()) break;
      held.push_back(*s);
    }
    CHECK(!d.mesb.hw_init() && d.mesb.status() == MesBlockStatus::kNoWriteback && d.mesb.ring() == nullptr);
    for (uint32_t s : held) d.platform.wb->free(s);
    CHECK(d.platform.wb->used() == used);
    // With room again it comes up.
    CHECK(d.mesb.hw_init() && d.mesb.running());
    d.down_from_gc();
    check_released(d, __LINE__);
  }
}

void test_refusals() {
  {  // Stages out of order: before the GC block's software init, the hardware init before the software init, the GC not running.
    Device d;
    CHECK(!d.mesb.sw_init() && d.mesb.status() == MesBlockStatus::kNotReady);
    CHECK(!d.mesb.hw_init() && d.mesb.status() == MesBlockStatus::kNotReady && !d.mesb.suspend() && !d.mesb.resume());
    CHECK(d.gmc.sw_init() && d.gmc.hw_init() && d.platform.after_gmc_hw_init() && d.gcb.sw_init() && d.mesb.sw_init());
    CHECK(!d.mesb.hw_init() && d.mesb.status() == MesBlockStatus::kNoGc && d.gc_regs.write_count() == 0);
    d.down_from_gc();
    check_released(d, __LINE__);
  }
  auto refused = [](void (*change)(Device&)) {
    Device d;
    change(d);
    const amd_core::BringUpResult r = d.bringup.init();
    const bool ok = !r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 2 && d.mesb.status() == MesBlockStatus::kBadConfig;
    if (!ok) printf("  (status %s, stage %d, block %d)\n", mes_block_status_name(d.mesb.status()), static_cast<int>(r.stage), r.block);
    d.bringup.fini();
    check_released(d, __LINE__);
    return ok;
  };
  CHECK(refused([](Device& d) { d.mes_config.chip = nullptr; }));
  CHECK(refused([](Device& d) { d.mes_config.doorbells = nullptr; }));
  CHECK(refused([](Device& d) { d.mes_config.gc_bases = ArrayView<const uint32_t>(); }));
  CHECK(refused([](Device& d) { d.mes_config.sdma_instances = 0; }));
  CHECK(refused([](Device& d) { d.mes_config.sdma_instances = 3; }));
  CHECK(refused([](Device& d) { d.mes_config.gc = {10, 3, 0}; }));    // no MES
  CHECK(refused([](Device& d) { d.mes_config.gc = {12, 0, 0}; }));    // MES 12: not this unit's
  CHECK(refused([](Device& d) { d.mes_config.doorbell_page_slot = 0x1000; }));   // the page's slots end past the 16 KiB BAR
  CHECK(refused([](Device& d) { d.mes_config.event_log_bytes = 6; }));
  CHECK(refused([](Device& d) { d.mes_config.event_log_bytes = kMesEventLogMaxBytes + 4; }));
  {  // The GTT memory is full at the block's software init: nothing is kept; with room again it comes up.
    Device d;
    CHECK(d.gmc.sw_init() && d.gmc.hw_init() && d.platform.after_gmc_hw_init() && d.gcb.sw_init());
    std::vector<GttBuffer> held;
    GttBuffer b;
    while (d.memory.allocate(4096, &b) == MemoryStatus::kOk) held.push_back(b);
    CHECK(!d.mesb.sw_init() && d.mesb.status() == MesBlockStatus::kMemory && d.mesb.memory_status() == MemoryStatus::kNoMemory);
    CHECK(!d.mesb.memory().valid());
    for (const GttBuffer& h : held) CHECK(d.memory.release(h) == MemoryStatus::kOk);
    CHECK(d.mesb.sw_init() && d.mesb.memory().valid());
    d.down_from_gc();
    check_released(d, __LINE__);
  }
}

void test_out_of_memory() {
  bool reached = false;
  for (uint32_t n = 0; n < 300 && !reached; ++n) {
    Device d;
    d.arena.fail_after(n);
    const amd_core::BringUpResult r = d.bringup.init();
    d.arena.clear_failures();
    if (r.ok) {
      reached = true;
      CHECK(d.mesb.running());
    } else {
      const bool mes_object = r.stage == amd_core::BringUpStage::kHwInitPhase2 && r.block == 2 && d.mesb.status() == MesBlockStatus::kNoObject;
      const bool gc_object = r.stage == amd_core::BringUpStage::kHwInitPhase2 && r.block == 1 && d.gcb.status() == GcBlockStatus::kNoObject;
      CHECK(r.stage == amd_core::BringUpStage::kSwInit || r.stage == amd_core::BringUpStage::kGmcSteps || mes_object || gc_object);
    }
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  CHECK(reached);
}

}  // namespace

int main() {
  test_bring_up();
  test_legacy_kiq();
  test_firmware_versions();
  test_kernel_queues_disabled();
  test_event_log();
  test_failures();
  test_refusals();
  test_out_of_memory();
  if (g_failed != 0) {
    printf("AmdNavi3xMesBlockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xMesBlockTest: all passed\n");
  return 0;
}
