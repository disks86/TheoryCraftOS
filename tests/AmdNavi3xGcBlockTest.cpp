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

// Host test of the GC block of the GC 11 bring-up (AmdNavi3xGcBlock; Navi3x.md 7.1 step 7, 7.3, 7.4, 7.5 steps 1 to 4, 10.3, 10.4, 10.6,
// 11.2, 9.4 / 9.5, 15.3): run through AmdCore's sequencer after the real GMC block on a Navi 31 register model (MMHUB 3.0.0, GC 11.0.0,
// NBIO 4.3) with the kernel GTT memory of AmdNavi3xMemory and the device's write-back page, and a GC 11 CP model (tests/FakeAmdNavi3xCp.hpp)
// on the KIQ and on every kernel ring, all over the block's own memory: the queue memory and the clear-state buffer in VRAM, the PSP / RS64
// init end to end (CSB published, MES KIQ started, kernel queues mapped, clear state on gfx ring 0, every ring tested), the GFXHUB joining
// the GART flushes, clock gating, suspend and resume (the CSB rewritten), teardown with everything given back; the legacy KIQ; one gfx
// ring with kernel queues disabled; a hung ring undone; every refusal and failure of the software init, and allocation failure at every
// index.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xCp.hpp"
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeAmdNavi3xSdma.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSdmaBlock.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using drivertest::DmaArena;
using drivertest::FakeAmdNavi3xCp;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeAmdNavi3xSdmaEngine;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gcr = hardware::amd_navi3x::reg::gc;
namespace hub = hardware::amd_navi3x::reg::hub;
namespace n43 = hardware::amd_navi3x::reg::nbio_4_3_0;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMmBases[2] = {0x1A000, 0x1B000};
constexpr uint64_t kVisible = 16ull << 20;
constexpr reg::GcHeader kHeader = reg::GcHeader::Gc1100;

template <class R> uint64_t at() { return reg::gc_byte(R::at(kHeader)); }

struct Hdp final : IHdpFlush {
  bool flush_hdp() override { return true; }
};

struct Device;

// The device-wide steps: the write-back page after GMC's hardware init, and (in create_ib_pools, which runs after every software init and
// before any hardware init) the CP models attached to the rings the GC block built.
struct Platform final : amd_core::IBringUpPlatform, IIhWritebackSource {
  explicit Platform(Device& d) : device(d) {}
  Device& device;
  GttBuffer wb_buffer;
  Optional<amd_core::AmdCoreWriteback> wb;
  bool make_writeback = true;
  uint32_t fill_slots = 0;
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
  explicit Device(bool mes_kiq_file = true) : nbio(nbio_mmio, NbioModel::kNbio43, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6)) {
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
    // The GC as the PSP left it: boot-load complete, GB_ADDR_CONFIG set, every GFXHUB invalidation engine answering, the RLC answering
    // safe-mode requests, a legacy KIQ dequeue finishing at once.
    gc_regs.poke(at<gcr::RlcRlcsBootloadStatus>(), 0x80000000);
    gc_regs.poke(at<gcr::GbAddrConfig>(), 0x00000544);
    gc_regs.define(at<gcr::RlcSafeMode>()).self_clearing(1);
    const hub::HubTable& t = gfxhub_table(kHeader);
    AmdNavi3xHub probe(gc_regs, t, HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2));
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      gc_regs.poke(gfx_at(t.eng0_ack, e * probe.engine_stride()), 0xFFFF);
      if (t.eng0_sem.present) gc_regs.poke(gfx_at(t.eng0_sem, e * probe.engine_stride()), 1);
    }
    gfx_stride = probe.engine_stride();
    gc_regs.define(at<gcr::CpHqdDequeueRequest>()).on_write([this](uint64_t v) {
      if (v != 0) gc_regs.poke(at<gcr::CpHqdActive>(), 0);
    });
    firmware.cp = CpArchitecture::kRs64;
    firmware.pfp.start_address = 0x10000;
    firmware.me.start_address = 0;   // the 8.3 default (0x3000) is used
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
    sdma_config.instances = 2;
    sdma_config.usec_timeout_us = 300;
    sdma_config.doorbells = &doorbells;
    sdma_config.nbio = &nbio;
  }
  // An SDMA register of instance i's queue 0 (10.7), as a byte offset.
  template <class R> static uint64_t sdma_at(uint32_t instance) { return reg::gc_byte(sdma_queue_register(R::at(kHeader), instance, 0)); }
  template <class R> static uint64_t sdma_instance_at(uint32_t instance) { return reg::gc_byte(sdma_register(R::at(kHeader), instance)); }
  uint32_t s2a_entry2() { return nbio_fake.value(n43::S2aDoorbellEntry2Ctrl::kRegister); }
  static uint64_t mm_at(hub::HubReg r, uint32_t extra = 0) { return (uint64_t{kMmBases[r.segment]} + r.index + extra) * 4; }
  static uint64_t gfx_at(hub::HubReg r, uint32_t extra = 0) { return (uint64_t{reg::kGcSegmentBase[r.segment]} + r.index + extra) * 4; }
  // GFXHUB invalidation requests written so far, on any engine.
  size_t gfxhub_requests() const {
    size_t n = 0;
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) n += gc_regs.writes_to(gfx_at(gfxhub_table(kHeader).eng0_req, e * gfx_stride)).size();
    return n;
  }
  void attach_cps() {
    cps.clear();
    if (!platform.wb.has_value()) return;
    amd_core::AmdCoreWriteback& w = *platform.wb;
    ArrayView<uint32_t> wb_words;
    CHECK(platform.wb_buffer.cpu.try_cast<uint32_t>(&wb_words));
    // Over the ring memory the software init laid out (the ring objects come with the hardware init).
    auto attach = [&](ArrayView<uint32_t> ring, uint32_t doorbell_slot) {
      cps.push_back(std::make_unique<FakeAmdNavi3xCp>(gc_regs, doorbells, doorbell_slot, ring, wb_words, w.gpu_address(0),
                                                       ArrayView<uint32_t>(ib.data(), ib.size()), 0x0000900000000000ull));
    };
    attach(gcb.kiq_ring_memory(), gcb.kiq_doorbell_slot());
    for (uint32_t i = 0; i < gcb.ring_count(); ++i) attach(gcb.ring_memory(i), doorbell::slot(gcb.host_ring(i)->slot.doorbell_index));
    sdmas.clear();
    for (uint32_t i = 0; i < sdmab.instances(); ++i) {
      if (sdmab.ring_memory(i).empty()) continue;
      sdmas.push_back(std::make_unique<FakeAmdNavi3xSdmaEngine>(doorbells, doorbell::slot(doorbell::sdma_engine(i)), sdmab.ring_memory(i),
                                                                 wb_words, w.gpu_address(0)));
    }
  }
  void restart_cps() {
    for (auto& cp : cps) cp->restart();
    for (auto& e : sdmas) e->restart();
  }
  FakeAmdNavi3xSdmaEngine& sdma(uint32_t i) { return *sdmas[i]; }
  // CP model 0 is the KIQ's, i + 1 kernel ring i's.
  FakeAmdNavi3xCp& cp(uint32_t i) { return *cps[i]; }

  const ChipInfo& chip = chip_info(Chip::kNavi31);
  FakeAmdNavi3xNbio nbio_fake{NbioModel::kNbio43};
  FakeDriverTime time;
  amd_core::AmdCoreMmio nbio_mmio{nbio_fake.bar, time};
  AmdNavi3xNbio nbio;
  RegisterModel hub_regs{"mmhub", 0x100000};
  AmdNavi3xHub mmhub{hub_regs, hub::kMmhub3_0_0, HubKind::kMm, ArrayView<const uint32_t>(kMmBases, 2)};
  RegisterModel gc_regs{"gc", 0x100000};
  amd_core::AmdCoreMmio gc_mmio{gc_regs, time};
  RegisterModel doorbells{"doorbells", 0x2000};
  uint32_t gfx_stride = 0;
  DmaArena arena;
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVisible, 0x55);
  std::vector<uint32_t> ib = std::vector<uint32_t>(64, 0);
  AmdNavi3xMemory memory{arena};
  Hdp hdp;
  GmcBlockConfig gmc_config;
  Gc11Firmware firmware;
  GcBlockConfig gc_config;
  SdmaBlockConfig sdma_config;
  AmdNavi3xGmcBlock gmc{mmhub, memory, hdp, time, gmc_config};
  Platform platform{*this};
  AmdNavi3xGcBlock gcb{gc_regs, gc_mmio, memory, gmc, platform, hdp, time, arena, gc_config};
  AmdNavi3xSdmaBlock sdmab{gcb.gc(), gc_mmio, memory, platform, time, arena, sdma_config};
  std::vector<std::unique_ptr<FakeAmdNavi3xCp>> cps;
  std::vector<std::unique_ptr<FakeAmdNavi3xSdmaEngine>> sdmas;
  amd_core::IAmdBlock* list[3] = {&gmc, &gcb, &sdmab};
  amd_core::AmdCoreBringUp bringup{ArrayView<amd_core::IAmdBlock* const>(list, 3), platform, true, false};
};

bool Platform::after_gmc_hw_init() {
  if (!make_writeback) return true;
  if (device.memory.allocate(amd_core::AmdCoreWriteback::kWords * 4, &wb_buffer) != MemoryStatus::kOk) return false;
  ArrayView<uint32_t> words;
  if (!wb_buffer.cpu.try_cast<uint32_t>(&words)) return false;
  amd_core::AmdCoreWriteback& w = wb.emplace(words, wb_buffer.gpu);
  for (uint32_t i = 0; i < fill_slots; ++i) (void)w.allocate();
  return w.valid();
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

void check_released(Device& d, int line) {
  const bool ok = d.gcb.kiq_ring() == nullptr && d.gcb.ring_count() == 0 && !d.gcb.queue_memory().valid() &&
                  !d.gcb.clear_state_buffer().valid() && d.gcb.gfxhub() == nullptr && !d.gcb.running() && d.memory.vram_buffers() == 0 &&
                  d.sdmab.ring(0) == nullptr && d.sdmab.ring(1) == nullptr && !d.sdmab.memory().valid() && !d.sdmab.running();
  if (!ok) {
    printf("FAILED line %d: GC block not released\n", line);
    ++g_failed;
  }
}

void test_bring_up() {
  Device d;
  const amd_core::BringUpResult r = d.bringup.init();
  CHECK(r.ok && d.gcb.running() && d.gcb.status() == GcBlockStatus::kOk && d.gcb.mes_kiq());
  if (!r.ok) {
    printf("  (stage %d block %d, gc %s, host %s, step %s)\n", static_cast<int>(r.stage), r.block, gc_block_status_name(d.gcb.status()),
           gc_host_status_name(d.gcb.host_status()), gc_step_name(d.gcb.init_result().failed));
    return;
  }
  // RS64: one gfx ring (3) and the two compute rings asked for; the queue memory holds the 1 MiB KIQ ring, 8 KiB per kernel ring, an MQD
  // page each and the EOP buffers (KIQ and compute rings).
  CHECK(d.gcb.topology().gfx_rings == 1 && d.gcb.topology().compute_rings == 2 && d.gcb.ring_count() == 3);
  CHECK(d.gcb.kiq_ring()->size_words() == (1u << 20) / 4 && d.gcb.ring(0)->size_words() == 2048 && d.gcb.ring(2)->size_words() == 2048);
  const uint64_t q = d.gcb.queue_memory().gpu, qn = d.gcb.queue_memory().cpu.size();
  CHECK(qn == (1u << 20) + 3 * 8192 + 4 * 4096 + 2 * 4096);
  CHECK(d.gcb.kiq_ring()->gpu_address() == q && d.gcb.host_kiq().mqd_gpu % 4096 == 0 && d.gcb.host_kiq().eop_gpu % 256 == 0);
  for (uint32_t i = 0; i < d.gcb.ring_count(); ++i) {
    const GcHostRing& hr = *d.gcb.host_ring(i);
    CHECK(hr.ring == d.gcb.ring(i) && hr.mqd_gpu >= q && hr.mqd_gpu < q + qn && hr.mqd_gpu % 4096 == 0);
    CHECK(hr.slot.type == amd_core::MesQueueType::kGfx ? hr.eop_gpu == 0 : (hr.eop_gpu % 256 == 0 && hr.eop_gpu < q + qn));
  }
  // 7.4 (PSP load): the CSB is published at its VRAM MC address with its byte length, and the VRAM holds build_clear_state()'s words.
  const VramBuffer& csb = d.gcb.clear_state_buffer();
  CHECK(csb.valid() && csb.mc >= 0x0000008000000000ull && csb.cpu.size() == uint64_t{clear_state_words()} * 4);
  CHECK(d.gc_regs.peek(at<gcr::RlcCsibAddrLo>()) == (static_cast<uint32_t>(csb.mc) & 0xFFFFFFFCu));
  CHECK(d.gc_regs.peek(at<gcr::RlcCsibAddrHi>()) == static_cast<uint32_t>(csb.mc >> 32));
  CHECK(d.gc_regs.peek(at<gcr::RlcCsibLength>()) == clear_state_words() * 4);
  std::vector<uint32_t> want(clear_state_words());
  CHECK(build_clear_state(ArrayView<uint32_t>(want.data(), want.size())));
  CHECK(memcmp(csb.cpu.data(), want.data(), want.size() * 4) == 0);
  // 8.7: the RS64 program counters from the headers (the ME's from the 0x3000 default): (start_hi << 30) | (start_lo >> 2).
  CHECK(d.gc_regs.wrote_in_order({{at<gcr::CpPfpPrgrmCntrStart>(), 0x10000 >> 2}}));
  CHECK(d.gc_regs.wrote_in_order({{at<gcr::CpMePrgrmCntrStart>(), 0x3000 >> 2}}));
  // 7.5: both MES pipes run, the KIQ pipe's queue is programmed from its MQD, the KIQ entry of RLC_CP_SCHEDULERS is set.
  CHECK(d.gc_regs.peek(at<gcr::CpMesCntl>()) == (1u << 26 | 1u << 27) && d.gc_regs.peek(at<gcr::RlcCpSchedulers>()) == 0xE800);
  CHECK(d.gc_regs.wrote_in_order({{at<gcr::CpMesPrgrmCntrStart>(), 0x100000 >> 2}, {at<gcr::CpMesPrgrmCntrStart>(), 0x140000 >> 2}}));
  CHECK(d.gc_regs.wrote_in_order({{at<gcr::CpMqdBaseAddr>(), static_cast<uint32_t>(d.gcb.host_kiq().mqd_gpu)}, {at<gcr::CpHqdActive>(), 1}}));
  // 10.4: SET_RESOURCES and one MAP_QUEUES per kernel ring on the KIQ, the MQD addresses of the block's memory.
  CHECK(d.cp(0).packets_of(0xA0).size() == 1);
  const auto maps = d.cp(0).packets_of(0xA2);
  CHECK(maps.size() == 3);
  for (size_t i = 0; i < maps.size() && i < 3; ++i) CHECK(maps[i][3] == static_cast<uint32_t>(d.gcb.host_ring(static_cast<uint32_t>(i))->mqd_gpu));
  // 11.2 on gfx ring 0, 10.6 on every ring (and the KIQ).
  CHECK(d.cp(1).packets_of(0x4A).size() == 2 && d.cp(1).packets_of(0x12).size() == 1);
  CHECK(d.gc_regs.peek(at<gcr::CpMaxContext>()) == 7 && d.gc_regs.peek(at<gcr::CpDeviceId>()) == 1);
  for (uint32_t i = 0; i < 4; ++i) CHECK(d.cp(i).packets_of(0x79).size() == 1 && d.cp(i).bad == 0);
  for (uint32_t i = 0; i < d.gcb.ring_count(); ++i) CHECK(d.gcb.ring(i)->ready());
  // 9.4: the GFXHUB is on with the GMC block's windows (the GART table's PDE in context 0).
  const hub::HubTable& t = gfxhub_table(kHeader);
  CHECK((d.gc_regs.peek(Device::gfx_at(t.context0_cntl)) & 1) == 1);
  // 7.3 step 16: the CP fault interrupts are on.
  CHECK(gcr::CpIntCntlRing0::kPrivRegIntEnable.take(d.gc_regs.peek(at<gcr::CpIntCntlRing0>())) == 1);
  CHECK(d.gcb.step_facts() && d.gcb.step_facts()->addr_config.pipes != 0);
  CHECK(d.gc_regs.violations().empty() && !d.gcb.gc().faulted());

  // SDMA (7.1 step 8, 10.7): both instances' kernel queues started on their rings (8 KiB, doorbell 0x100 + 10 x i), the doorbells routed
  // with S2A entry 2 (15.1), each ring tested with a WRITE.
  CHECK(d.sdmab.running() && d.sdmab.status() == SdmaBlockStatus::kOk && d.sdmab.memory().cpu.size() == 2 * 8192);
  for (uint32_t i = 0; i < 2; ++i) {
    amd_core::AmdCoreRing& ring = *d.sdmab.ring(i);
    CHECK(ring.ready() && ring.size_words() == 2048 && ring.config().doorbell_slot == doorbell::slot(0x100 + 10 * i));
    CHECK(d.gc_regs.peek(Device::sdma_at<gcr::Sdma0Queue0RbBase>(i)) == static_cast<uint32_t>(ring.gpu_address() >> 8));
    CHECK((d.gc_regs.peek(Device::sdma_at<gcr::Sdma0Queue0RbCntl>(i)) & 1) == 1);
    CHECK(d.sdma(i).writes == 1 && d.sdma(i).unknown == 0);
  }
  CHECK((d.s2a_entry2() & 1) == 1);

  // 9.5: a GART change is flushed on the GFXHUB too now.
  const size_t before = d.gfxhub_requests();
  GttBuffer extra;
  CHECK(d.memory.allocate(4096, &extra) == MemoryStatus::kOk);
  CHECK(d.gfxhub_requests() > before);
  CHECK(d.memory.release(extra) == MemoryStatus::kOk);

  // 15.3 clock gating through the late init (Navi 31 has GFX clock gating; no GFX power gating on a discrete chip).
  CHECK(d.bringup.late_init(false).ok && d.gcb.power_status() == PowerStatus::kNotApplicable);
  CHECK(d.gc_regs.writes_to(at<gcr::RlcSafeMode>()).size() >= 2);

  // Suspend: the queues unmapped through the KIQ, the MES halted, the GFXHUB off and out of the GART flushes.
  CHECK(d.bringup.suspend().ok && !d.gcb.running());
  CHECK(d.cp(0).packets_of(0xA3).size() == 3 && (d.gc_regs.peek(at<gcr::CpMesCntl>()) & (1u << 30)));
  CHECK(!d.sdmab.running() && !d.sdmab.ring(0)->ready());
  CHECK((d.gc_regs.peek(Device::sdma_at<gcr::Sdma0Queue0RbCntl>(1)) & 1) == 0 &&
        gcr::Sdma0F32Cntl::kHalt.take(d.gc_regs.peek(Device::sdma_instance_at<gcr::Sdma0F32Cntl>(1))) == 1);
  CHECK((d.gc_regs.peek(Device::gfx_at(t.context0_cntl)) & 1) == 0);
  const size_t asleep = d.gfxhub_requests();
  CHECK(d.memory.allocate(4096, &extra) == MemoryStatus::kOk);
  CHECK(d.gfxhub_requests() == asleep);
  CHECK(d.memory.release(extra) == MemoryStatus::kOk);
  // VRAM lost the CSB while asleep: resume writes it again, runs the list, every ring is tested again.
  memset(d.gcb.clear_state_buffer().cpu.data(), 0xEE, d.gcb.clear_state_buffer().cpu.size());
  d.restart_cps();
  CHECK(d.bringup.resume().ok && d.gcb.running());
  CHECK(memcmp(csb.cpu.data(), want.data(), want.size() * 4) == 0);
  for (uint32_t i = 0; i < 4; ++i) CHECK(d.cp(i).packets_of(0x79).size() == 2);
  CHECK(d.cp(1).packets_of(0x4A).size() == 4);
  // SDMA started again from pointer 0 and tested again.
  CHECK(d.sdmab.running() && d.sdma(0).writes == 2 && d.sdma(1).writes == 2);
  CHECK(d.gfxhub_requests() >= asleep);
  CHECK(d.memory.allocate(4096, &extra) == MemoryStatus::kOk && d.gfxhub_requests() > asleep);
  CHECK(d.memory.release(extra) == MemoryStatus::kOk);

  // Teardown: the queues unmapped, every buffer, ring slot and object given back.
  d.bringup.fini();
  check_released(d, __LINE__);
  CHECK(d.cp(0).packets_of(0xA3).size() == 6);
  CHECK((d.s2a_entry2() & 1) == 0);   // the SDMA doorbell route taken back
  CHECK(!d.memory.ready() && d.arena.live_device_allocations() == 0);
}

void test_legacy_kiq() {
  Device d(false);   // no `_mes1.bin`: the legacy KIQ on ME 1
  CHECK(d.bringup.init().ok && !d.gcb.mes_kiq());
  // The last queue of the last pipe (4 pipes x 4 queues: pipe 3, queue 3): scheduler0 = 0x80 | 1 << 5 | 3 << 3 | 3; no MES start.
  CHECK(d.gcb.host_kiq().legacy_pipe == 3 && d.gcb.host_kiq().legacy_queue == 3);
  CHECK(d.gc_regs.peek(at<gcr::RlcCpSchedulers>()) == 0xBB && d.gc_regs.writes_to(at<gcr::CpMesCntl>()).empty());
  CHECK(field(d.gcb.host_kiq().mqd[mqd::compute::kCpHqdPqDoorbellControl], 2, 26) == doorbell::slot(doorbell::kKiq));
  CHECK(d.cp(0).packets_of(0xA2).size() == 3 && d.gcb.ring(2)->ready());
  d.bringup.fini();
  check_released(d, __LINE__);
  CHECK(d.gc_regs.peek(at<gcr::RlcCpSchedulers>()) == 0);
}

void test_one_ring() {
  Device d;
  d.gc_config.kernel_queues_disabled = true;
  CHECK(d.bringup.init().ok);
  CHECK(d.gcb.ring_count() == 1 && d.gcb.topology().gfx_rings == 1 && d.gcb.topology().compute_rings == 0);
  CHECK(d.cp(0).packets_of(0xA2).size() == 1 && d.cp(1).packets_of(0x79).size() == 1);
  d.bringup.fini();
  check_released(d, __LINE__);
}

void test_hung_ring() {
  Device d;
  // A compute ring that never runs: the GC init stops at the ring tests and is undone; the sequencer tears everything down.
  d.gc_config.ring_test_timeout_us = 100;
  {
    // Run the software stages by hand so the stall can be set between them.
    CHECK(d.gmc.sw_init() && d.platform.allocate_mc_scratch_page() && d.gmc.hw_init() && d.platform.after_gmc_hw_init());
    CHECK(d.gcb.sw_init() && d.gcb.kiq_ring() == nullptr && d.gcb.ring(0) == nullptr);
    d.attach_cps();
    d.cp(3).stalled = true;
    CHECK(!d.gcb.hw_init() && d.gcb.status() == GcBlockStatus::kInit);
    CHECK(d.gcb.init_result().failed == GcStep::kRingTests && d.gcb.host_status() == GcHostStatus::kRingTest);
    CHECK(!d.gcb.running() && (d.gc_regs.peek(at<gcr::CpMesCntl>()) & (1u << 30)) && d.cp(0).packets_of(0xA3).size() == 3);
    // The rings and their write-back slots went with the failed hardware init; only the page's own users are left.
    CHECK(d.gcb.kiq_ring() == nullptr && d.gcb.ring(0) == nullptr && d.platform.wb->used() == 0);
    // GART changes are not flushed on the GFXHUB after the failure.
    const size_t before = d.gfxhub_requests();
    GttBuffer extra;
    CHECK(d.memory.allocate(4096, &extra) == MemoryStatus::kOk && d.gfxhub_requests() == before);
    CHECK(d.memory.release(extra) == MemoryStatus::kOk);
    // The stages after a failed hardware init refuse; teardown releases everything.
    CHECK(!d.gcb.suspend() && d.gcb.status() == GcBlockStatus::kNotReady && !d.gcb.resume());
    d.gcb.hw_fini();
    d.gcb.sw_fini();
    check_released(d, __LINE__);
    d.gmc.hw_fini();
    d.platform.undo_gmc_steps();
    d.gmc.sw_fini();
  }
  CHECK(d.arena.live_device_allocations() == 0);
}

void test_sdma() {
  {  // A hung second instance: the SDMA block fails its ring test, stops both instances, takes the route back; the sequencer tears the GC
     // down too.
    Device d;
    d.sdma_config.usec_timeout_us = 100;
    CHECK(d.gmc.sw_init() && d.gmc.hw_init() && d.platform.after_gmc_hw_init() && d.gcb.sw_init() && d.sdmab.sw_init());
    d.attach_cps();
    d.sdma(1).stalled = true;
    CHECK(d.gcb.hw_init());
    CHECK(!d.sdmab.hw_init() && d.sdmab.status() == SdmaBlockStatus::kRingTest && d.sdmab.failed_instance() == 1);
    CHECK(d.sdmab.sdma_status() == SdmaStatus::kTimeout && !d.sdmab.running() && d.sdmab.ring(0) == nullptr);
    CHECK(d.sdma(0).writes == 1 && (d.s2a_entry2() & 1) == 0);
    CHECK(gcr::Sdma0F32Cntl::kHalt.take(d.gc_regs.peek(Device::sdma_instance_at<gcr::Sdma0F32Cntl>(0))) == 1);
    CHECK(!d.sdmab.suspend() && d.sdmab.status() == SdmaBlockStatus::kNotReady);
    d.sdmab.sw_fini();
    d.gcb.hw_fini();
    d.gcb.sw_fini();
    check_released(d, __LINE__);
    d.gmc.hw_fini();
    d.platform.undo_gmc_steps();
    d.gmc.sw_fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // One instance (an APU's count): one ring, the route sized for one engine.
    Device d;
    d.sdma_config.instances = 1;
    CHECK(d.bringup.init().ok && d.sdmab.ring(0) && d.sdmab.ring(1) == nullptr && d.sdmab.memory().cpu.size() == 8192);
    CHECK(d.sdma(0).writes == 1 && (d.s2a_entry2() & 1) == 1);
    d.bringup.fini();
    check_released(d, __LINE__);
  }
  {  // Refused at software init: no instance, three instances, no NBIO.
    for (uint32_t n : {0u, 3u}) {
      Device d;
      d.sdma_config.instances = n;
      const amd_core::BringUpResult r = d.bringup.init();
      CHECK(!r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 2 && d.sdmab.status() == SdmaBlockStatus::kBadConfig);
      d.bringup.fini();
      check_released(d, __LINE__);
    }
    Device d;
    d.sdma_config.nbio = nullptr;
    CHECK(!d.bringup.init().ok && d.sdmab.status() == SdmaBlockStatus::kBadConfig);
    d.bringup.fini();
  }
  {  // Stages out of order.
    Device d;
    CHECK(!d.sdmab.hw_init() && d.sdmab.status() == SdmaBlockStatus::kNotReady && !d.sdmab.resume());
  }
  CHECK(strcmp(sdma_block_status_name(SdmaBlockStatus::kRingTest), "SDMA ring test failed") == 0);
}

// 15.4 through the blocks: the per-queue reset of a kernel ring, the GFX soft reset with the CP restarted from 7.3 step 14, a soft reset
// whose restart fails (the block still suspends and tears down), the SDMA queue reset and engine soft reset with the queue started again.
void test_recovery() {
  Device d;
  uint32_t affected = 0xFF;
  CHECK(!d.gcb.reset_ring(0, &affected) && d.gcb.status() == GcBlockStatus::kNotReady && affected == 0);
  CHECK(!d.gcb.soft_reset() && d.gcb.status() == GcBlockStatus::kNotReady);
  CHECK(!d.sdmab.reset_queue(0) && !d.sdmab.soft_reset(0) && d.sdmab.status() == SdmaBlockStatus::kNotReady);
  CHECK(d.bringup.init().ok);
  // The queue models: MAP_QUEUES loads a fresh MQD (the engine reads from word 0), the KIQ's own HQD likewise when it is programmed.
  d.cp(0).on_packet = [&d](const std::vector<uint32_t>& p) {
    if (p.size() < 3 || ((p[0] >> 8) & 0xFF) != 0xA2) return;
    for (uint32_t i = 0; i < d.gcb.ring_count(); ++i)
      if (doorbell::slot(d.gcb.host_ring(i)->slot.doorbell_index) << 2 == p[2]) d.cp(i + 1).restart();
  };
  d.gc_regs.define(at<gcr::CpHqdActive>()).on_write([&d](uint64_t v) {
    if (v == 1) d.cp(0).restart();
  });
  d.gc_regs.define(at<gcr::CpVmidReset>()).self_clearing(~uint64_t{0}, 3);
  // Per-queue reset of the gfx ring and of a compute ring: each programmed again and tested.
  const size_t maps = d.cp(0).packets_of(0xA2).size();
  CHECK(d.gcb.reset_ring(0, &affected) && affected == 1u && d.gcb.ring(0)->ready() && d.cp(1).packets_of(0x79).size() == 2);
  CHECK(d.gcb.reset_ring(2, &affected) && affected == 4u && d.gcb.ring(2)->ready() && d.cp(0).packets_of(0xA2).size() == maps + 2);
  CHECK(!d.gcb.reset_ring(3, &affected) && d.gcb.status() == GcBlockStatus::kInit);
  // GFX soft reset: GRBM_SOFT_RESET pulsed with the CP / GFX bits, the CP halted, then 14.1 onwards: the KIQ started again, every
  // kernel queue mapped again (no SET_RESOURCES missing: the KIQ is new) and tested.
  d.gc_regs.clear_log();
  const size_t maps2 = d.cp(0).packets_of(0xA2).size();
  CHECK(d.gcb.soft_reset() && d.gcb.status() == GcBlockStatus::kOk && d.gcb.power_status() == PowerStatus::kOk);
  const std::vector<uint64_t> grbm = d.gc_regs.writes_to(at<gcr::GrbmSoftReset>());
  CHECK(grbm.size() >= 2 && (grbm[grbm.size() - 2] & 1u) != 0 && (grbm.back() & 1u) == 0);
  CHECK(d.cp(0).packets_of(0xA2).size() == maps2 + d.gcb.ring_count() && d.cp(0).packets_of(0xA0).size() == 2);
  for (uint32_t i = 0; i < d.gcb.ring_count(); ++i) CHECK(d.gcb.ring(i)->ready());
  CHECK(d.gc_regs.writes_to(at<gcr::CpRbDoorbellRangeLower>()).size() == 1 && d.gcb.running());
  // A restart that fails at the ring tests: reported; the block still suspends (the steps still done are undone) and tears down.
  d.cp(3).stalled = true;
  CHECK(!d.gcb.soft_reset() && d.gcb.status() == GcBlockStatus::kInit && d.gcb.init_result().failed == GcStep::kRingTests);
  d.cp(3).stalled = false;
  // SDMA: the reset request clears when the engine took it; the queue starts again from an empty ring and passes its test.
  for (uint32_t i = 0; i < 2; ++i) {
    d.gc_regs.define(Device::sdma_instance_at<gcr::Sdma0QueueResetReq>(i)).on_write([&d, i](uint64_t v) {
      if (v != 0) {
        d.sdma(i).restart();
        d.gc_regs.poke(Device::sdma_instance_at<gcr::Sdma0QueueResetReq>(i), 0);
      }
    });
  }
  d.gc_regs.define(at<gcr::GrbmSoftReset>()).on_write([&d](uint64_t v) {
    for (uint32_t i = 0; i < 2; ++i)
      if (v & (1u << (23 + i))) d.sdma(i).restart();
  });
  const uint32_t writes0 = d.sdma(0).writes;
  CHECK(d.sdmab.reset_queue(0) && d.sdmab.ring(0)->ready() && d.sdma(0).writes == writes0 + 1);
  CHECK(d.gc_regs.writes_to(Device::sdma_instance_at<gcr::Sdma0QueueResetReq>(0)).back() == 1);
  const uint32_t writes1 = d.sdma(1).writes;
  d.gc_regs.clear_log();
  CHECK(d.sdmab.soft_reset(1) && d.sdmab.ring(1)->ready() && d.sdma(1).writes == writes1 + 1);
  CHECK((d.gc_regs.writes_to(at<gcr::GrbmSoftReset>()).front() & (1u << 24)) != 0);
  // A reset request that never clears: kReset, the ring not ready.
  d.gc_regs.define(Device::sdma_instance_at<gcr::Sdma0QueueResetReq>(0)).on_write([](uint64_t) {});
  d.gc_regs.poke(Device::sdma_instance_at<gcr::Sdma0QueueResetReq>(0), 1);
  CHECK(!d.sdmab.reset_queue(0) && d.sdmab.status() == SdmaBlockStatus::kReset && !d.sdmab.ring(0)->ready());
  CHECK(!d.sdmab.reset_queue(2) && d.sdmab.status() == SdmaBlockStatus::kNotReady);
  // An engine that does not answer after the reset: the ring test fails.
  d.sdma(1).stalled = true;
  CHECK(!d.sdmab.soft_reset(1) && d.sdmab.status() == SdmaBlockStatus::kRingTest && d.sdmab.failed_instance() == 1);
  d.bringup.fini();
  check_released(d, __LINE__);
  CHECK(d.arena.live_device_allocations() == 0);
}

void test_refusals() {
  {  // Stages out of order.
    Device d;
    CHECK(!d.gcb.hw_init() && d.gcb.status() == GcBlockStatus::kNotReady);
    CHECK(!d.gcb.suspend() && !d.gcb.resume());
    d.gcb.set_clock_gating(true);   // nothing running: nothing written
    CHECK(d.gc_regs.write_count() == 0);
  }
  auto refused = [](void (*change)(Device&), GcBlockStatus want) {
    Device d;
    change(d);
    const amd_core::BringUpResult r = d.bringup.init();
    const bool ok = !r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 1 && d.gcb.status() == want;
    if (!ok) printf("  (status %s, stage %d, block %d)\n", gc_block_status_name(d.gcb.status()), static_cast<int>(r.stage), r.block);
    d.bringup.fini();
    check_released(d, __LINE__);
    return ok && d.arena.live_device_allocations() == 0;
  };
  CHECK(refused([](Device& d) { d.gc_config.firmware = nullptr; }, GcBlockStatus::kBadConfig));
  CHECK(refused([](Device& d) { d.gc_config.doorbells = nullptr; }, GcBlockStatus::kBadConfig));
  CHECK(refused([](Device& d) { d.gc_config.nbio = nullptr; }, GcBlockStatus::kBadConfig));
  CHECK(refused([](Device& d) { d.gc_config.load = amd_core::FirmwareLoadMethod::kDirect; }, GcBlockStatus::kBadConfig));
  CHECK(refused([](Device& d) { d.gc_config.sdma_instances = 3; }, GcBlockStatus::kBadConfig));
  CHECK(refused([](Device& d) { d.gc_config.chip = &chip_info(Chip::kStrixPoint); }, GcBlockStatus::kBadConfig));   // another header
  CHECK(refused([](Device& d) { d.gc_config.compute_rings = 9; }, GcBlockStatus::kTopology));
  // The write-back page missing, with room for the KIQ only, or for nothing: refused at hardware init, with every slot given back.
  auto no_slots = [](void (*change)(Device&)) {
    Device d;
    change(d);
    const amd_core::BringUpResult r = d.bringup.init();
    const bool ok = !r.ok && r.stage == amd_core::BringUpStage::kHwInitPhase2 && r.block == 1 &&
                    d.gcb.status() == GcBlockStatus::kNoWriteback && d.gcb.kiq_ring() == nullptr && d.gcb.ring(0) == nullptr &&
                    (!d.platform.wb.has_value() || d.platform.wb->used() == d.platform.fill_slots) && d.gc_regs.write_count() == 0;
    d.bringup.fini();
    check_released(d, __LINE__);
    return ok && d.arena.live_device_allocations() == 0;
  };
  CHECK(no_slots([](Device& d) { d.platform.make_writeback = false; }));
  CHECK(no_slots([](Device& d) { d.platform.fill_slots = amd_core::AmdCoreWriteback::kSlots - 5; }));
  CHECK(no_slots([](Device& d) { d.platform.fill_slots = amd_core::AmdCoreWriteback::kSlots; }));
  {  // The GTT memory is full: nothing is kept.
    Device d;
    CHECK(d.gmc.sw_init() && d.gmc.hw_init() && d.platform.after_gmc_hw_init());
    std::vector<GttBuffer> held;
    GttBuffer b;
    while (d.memory.allocate(4096, &b) == MemoryStatus::kOk) held.push_back(b);
    CHECK(!d.gcb.sw_init() && d.gcb.status() == GcBlockStatus::kMemory && d.gcb.memory_status() == MemoryStatus::kNoMemory);
    check_released(d, __LINE__);
    for (const GttBuffer& h : held) CHECK(d.memory.release(h) == MemoryStatus::kOk);
    // No room in VRAM for the clear-state buffer: the queue memory and the rings are given back.
    std::vector<VramBuffer> vram;
    VramBuffer v;
    while (d.memory.allocate_vram(1u << 20, kGpuPageBytes, &v) == MemoryStatus::kOk) vram.push_back(v);
    while (d.memory.allocate_vram(kGpuPageBytes, kGpuPageBytes, &v) == MemoryStatus::kOk) vram.push_back(v);
    const uint32_t buffers = d.memory.buffers();
    CHECK(!d.gcb.sw_init() && d.gcb.status() == GcBlockStatus::kMemory && d.gcb.memory_status() != MemoryStatus::kOk);
    CHECK(d.memory.buffers() == buffers && d.gcb.ring_count() == 0 && !d.gcb.queue_memory().valid());
    for (const VramBuffer& h : vram) CHECK(d.memory.release_vram(h) == MemoryStatus::kOk);
    // With room again the block comes up.
    CHECK(d.gcb.sw_init() && d.gcb.ring_count() == 3);
    d.gcb.sw_fini();
    check_released(d, __LINE__);
    d.gmc.hw_fini();
    d.platform.undo_gmc_steps();
    d.gmc.sw_fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  CHECK(strcmp(gc_block_status_name(GcBlockStatus::kNoWriteback), "no write-back slot") == 0);
}

void test_out_of_memory() {
  bool reached = false;
  for (uint32_t n = 0; n < 200 && !reached; ++n) {
    Device d;
    d.arena.fail_after(n);
    const amd_core::BringUpResult r = d.bringup.init();
    d.arena.clear_failures();
    if (r.ok) {
      reached = true;
      CHECK(d.gcb.running());
    } else {
      // Software init, the GMC steps, or the GC's hardware init (its ring objects), with the GC block refusing for memory.
      CHECK(r.stage == amd_core::BringUpStage::kSwInit || r.stage == amd_core::BringUpStage::kGmcSteps ||
            (r.stage == amd_core::BringUpStage::kHwInitPhase2 && r.block == 1 && d.gcb.status() == GcBlockStatus::kNoObject) ||
            (r.stage == amd_core::BringUpStage::kHwInitPhase2 && r.block == 2 && d.sdmab.status() == SdmaBlockStatus::kNoObject));
    }
    d.bringup.fini();
    check_released(d, __LINE__);
    CHECK(d.arena.live_device_allocations() == 0);
  }
  CHECK(reached);
}

}  // namespace

int main() {
  test_bring_up();
  test_legacy_kiq();
  test_one_ring();
  test_hung_ring();
  test_sdma();
  test_recovery();
  test_refusals();
  test_out_of_memory();
  if (g_failed != 0) {
    printf("AmdNavi3xGcBlockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xGcBlockTest: all passed\n");
  return 0;
}
