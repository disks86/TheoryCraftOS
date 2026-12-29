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

// Host test of the IH block (Navi3x.md 7.1 step 3, 14.1, 14.3, 14.6) after the COMMON and GMC blocks, all driven through AmdCore's bring-up
// sequencer over register models of NBIO 4.3, MMHUB 3.0.0 and OSSSYS 6.0 (Navi 31, two rings, GART addresses with the PSP loading
// firmware) and OSSSYS 6.1 on Strix Point (one ring, bus addresses): the ring memory taken from the kernel GTT memory at software init, the
// rings built over it at hardware init with their write-pointer slots in the platform's write-back page, the ring registers and the NBIO
// dummy page after init, an entry written into the ring and dispatched, the clock gating and SRAM power gating on and off, suspend and
// resume, teardown with every buffer and write-back slot back, and each failure: an unsupported OSSSYS, ring memory exhausted or failing,
// no write-back page, a full write-back page, a failing bus master, stages out of order, and allocation failure at every index.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIhBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSocBlocks.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::DmaArena;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace hub = hardware::amd_navi3x::reg::hub;
namespace amd_core = hardware::amd_core;
namespace n43 = hardware::amd_navi3x::reg::nbio_4_3_0;
namespace n711 = hardware::amd_navi3x::reg::nbio_7_11_0;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0000008000000000ull;
constexpr uint32_t kMmBases[2] = {0x1A000, 0x1B000};
constexpr uint32_t kHdpBases[1] = {0x0F20};
constexpr uint64_t kHubBar = 0x100000;
constexpr uint64_t kDeviceVisible = 8ull << 20;
constexpr uint32_t kOsssysBase = 0x30000;   // dwords, inside the NBIO fake's BAR and clear of its segments
const uint32_t kOsssysBases[1] = {kOsssysBase};
uint64_t ob(uint32_t index) { return (uint64_t{kOsssysBase} + index) * 4; }
uint32_t bits(uint32_t value, uint32_t low, uint32_t high) { return (value >> low) & ((1u << (high - low + 1)) - 1); }

struct Hdp final : IHdpFlush {
  bool flush_hdp() override { return true; }
};

struct Bus final : IIhBusMaster {
  bool ok = true;
  int calls = 0;
  bool enable_bus_mastering() override {
    ++calls;
    return ok;
  }
};

// The device-wide steps; after_gmc_hw_init creates the write-back page in GTT memory (7.3 step 1), as the device's platform does.
struct Platform final : amd_core::IBringUpPlatform, IIhWritebackSource {
  explicit Platform(AmdNavi3xMemory& m) : memory(m) {}
  AmdNavi3xMemory& memory;
  GttBuffer wb_buffer;
  Optional<amd_core::AmdCoreWriteback> wb;
  bool make_writeback = true;
  uint32_t fill_slots = 0;   // slots taken from the page before the IH block runs
  std::vector<int> log;
  amd_core::AmdCoreWriteback* ih_writeback() override { return wb.get(); }
  bool allocate_mc_scratch_page() override { return true; }
  bool after_gmc_hw_init() override {
    log.push_back(2);
    if (!make_writeback) return true;
    if (memory.allocate(amd_core::AmdCoreWriteback::kWords * 4, &wb_buffer) != MemoryStatus::kOk) return false;
    ArrayView<uint32_t> words;
    if (!wb_buffer.cpu.try_cast<uint32_t>(&words)) return false;
    amd_core::AmdCoreWriteback& w = wb.emplace(words, wb_buffer.gpu);
    for (uint32_t i = 0; i < fill_slots; ++i) (void)w.allocate();
    return w.valid();
  }
  bool create_ib_pools() override { return true; }
  bool allocate_firmware_buffer() override { return true; }
  bool load_smu_firmware() override { return true; }
  bool finish_init() override { return true; }
  bool record_reset_magic() override { return true; }
  bool restore_partition_mode() override { return true; }
  void undo_gmc_steps() override {
    log.push_back(9);
    wb.reset();
    if (wb_buffer.valid()) (void)memory.release(wb_buffer);
    wb_buffer = GttBuffer{};
  }
};

struct Hits {
  int calls = 0;
  uint8_t source = 0;
};
void count_hit(void* context, const amd_core::IvEntry& iv) {
  Hits* h = static_cast<Hits*>(context);
  ++h->calls;
  h->source = iv.source;
}

IpVersion v(uint8_t major, uint8_t minor, uint8_t rev = 0) { return IpVersion{major, minor, rev, 0, 0}; }

struct Device {
  explicit Device(Chip chip_id = Chip::kNavi31, NbioModel model = NbioModel::kNbio43, IpVersion osssys = v(6, 0, 0), bool psp = true)
      : chip(chip_info(chip_id)), nbio_fake(model), nbio(mmio, model, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6)),
        ih(mmio, nbio, chip, osssys, ArrayView<const uint32_t>(kOsssysBases, 1), bus) {
    CHECK(nbio.configure_indirect() == NbioStatus::kOk);
    common_config.chip = &chip;
    common_config.init.nbio = model == NbioModel::kNbio43 ? v(4, 3, 0) : v(7, 11, 0);
    common_config.init.discrete = !chip.apu;
    common_config.doorbell_bus = 0x0000007FE0000000ull;
    common_config.hdp = &hdp_block;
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
    ih_config.psp_load = psp;
    ih_config.msi = true;
    ih_config.doorbells = &doorbells;
  }
  static uint64_t mm_at(hub::HubReg r, uint32_t extra = 0) { return (uint64_t{kMmBases[r.segment]} + r.index + extra) * 4; }
  uint32_t reg(uint32_t index) { return static_cast<uint32_t>(nbio_fake.bar.peek(ob(index))); }

  const ChipInfo& chip;
  FakeAmdNavi3xNbio nbio_fake;
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio{nbio_fake.bar, time};
  AmdNavi3xNbio nbio;
  Bus bus;
  AmdNavi3xIh ih;
  RegisterModel hdp_regs{"hdp", 0x10000};
  GatingBlock hdp_block{hdp_regs, ArrayView<const uint32_t>(kHdpBases, 1), IpVersion{6, 0, 0}};
  RegisterModel hub_regs{"mmhub", kHubBar};
  AmdNavi3xHub mmhub{hub_regs, hub::kMmhub3_0_0, HubKind::kMm, ArrayView<const uint32_t>(kMmBases, 2)};
  RegisterModel doorbells{"doorbells", 0x2000};
  DmaArena arena;
  std::vector<uint8_t> vram = std::vector<uint8_t>(kDeviceVisible, 0x55);
  AmdNavi3xMemory memory{arena};
  Hdp hdp;
  CommonBlockConfig common_config;
  GmcBlockConfig gmc_config;
  IhBlockConfig ih_config;
  AmdNavi3xCommonBlock common{nbio, common_config};
  AmdNavi3xGmcBlock gmc{mmhub, memory, hdp, time, gmc_config};
  Platform platform{memory};
  AmdNavi3xIhBlock ihb{ih, memory, mmio, platform, ih_config};
  amd_core::IAmdBlock* list[3] = {&common, &gmc, &ihb};
  amd_core::AmdCoreBringUp bringup{ArrayView<amd_core::IAmdBlock* const>(list, 3), platform, true, false};
};

void test_discrete() {
  Device d;
  CHECK(d.ih.supported());
  const amd_core::BringUpResult init = d.bringup.init();
  CHECK(init.ok && d.ihb.status() == IhBlockStatus::kOk && d.ihb.enabled() && d.bus.calls == 1);
  // The ring memory: 256 KiB each, in GTT memory (write-back page, ring 0, ring 1), GPU (GART) addresses on the rings.
  CHECK(d.ihb.plan().has_ring1 && d.ihb.ring0() != nullptr && d.ihb.ring1() != nullptr);
  CHECK(d.ihb.ring0_memory().cpu.size() == 256 * 1024 && d.ihb.ring1_memory().cpu.size() == 256 * 1024 && d.memory.buffers() == 3);
  CHECK(d.ihb.ring0()->gpu_address() == d.ihb.ring0_memory().gpu && d.ihb.ring1()->gpu_address() == d.ihb.ring1_memory().gpu);
  CHECK(!d.ihb.ring0()->bus_address() && d.ihb.ring0()->bytes() == 256 * 1024);
  // The write pointer of ring 0 in the platform's write-back page (14.3 step 4.3).
  const uint64_t wb_gpu = d.platform.wb_buffer.gpu;
  CHECK(d.ihb.ring0()->wptr_address() >= wb_gpu && d.ihb.ring0()->wptr_address() < wb_gpu + amd_core::AmdCoreWriteback::kWords * 4);
  // Ring registers of OSSSYS 6.0: base >> 8 and the high byte, MC_SPACE 4 (GPU address), RB_ENABLE, the doorbells.
  const uint64_t r0 = d.ihb.ring0_memory().gpu;
  CHECK(d.reg(0x81) == static_cast<uint32_t>(r0 >> 8) && d.reg(0x82) == ((r0 >> 40) & 0xFF));
  CHECK(bits(d.reg(0x80), 0, 0) == 1 && bits(d.reg(0x80), 28, 30) == 4 && bits(d.reg(0x80), 1, 5) == 16);
  CHECK(d.reg(0x86) == (static_cast<uint32_t>(d.ihb.ring0()->wptr_address()) & ~3u) && d.reg(0x87) == (0x2F0u | 1u << 28));
  const uint64_t r1 = d.ihb.ring1_memory().gpu;
  CHECK(d.reg(0x8D) == static_cast<uint32_t>(r1 >> 8) && bits(d.reg(0x8C), 0, 0) == 1 && d.reg(0x93) == (0x2F2u | 1u << 28));
  // The NBIO dummy page is AmdNavi3xMemory's, >> 8 (14.3 step 1); the IH doorbell range (S2A entry 1, offset 0x2F0, size 8).
  CHECK(d.nbio_fake.value(n43::BifBx0InterruptCntl2::kRegister) == static_cast<uint32_t>(d.memory.dummy_page_bus() >> 8));
  const uint32_t e1 = d.nbio_fake.value(n43::S2aDoorbellEntry1Ctrl::kRegister);
  CHECK(bits(e1, 0, 0) == 1 && bits(e1, 7, 16) == 0x2F0 && bits(e1, 17, 24) == 8);

  // An entry in ring 0 is dispatched: the client / source pair goes to the table's handler, the read pointer moves on.
  Hits hits;
  amd_core::AmdCoreIrqTable table;
  CHECK(table.add(0x0A, 0xB5, &count_hit, &hits));
  table.seal();
  ArrayView<uint32_t> ring0_words;
  CHECK(d.ihb.ring0_memory().cpu.try_cast<uint32_t>(&ring0_words));
  ring0_words[0] = 0x0Au | 0xB5u << 8;
  d.platform.wb->write(static_cast<uint32_t>((d.ihb.ring0()->wptr_address() - wb_gpu) / 4), 32);
  CHECK(d.ih.process(table) == 1 && hits.calls == 1 && hits.source == 0xB5 && d.ihb.ring0()->read_pointer() == 32);

  // Late init turns the gating on: the IH_CLK_CTRL soft overrides cleared, the SRAM power control enabled with deep sleep.
  constexpr uint32_t kOverrides = 1u << 27 | 1u << 28 | 1u << 29 | 1u << 30 | 1u << 31;
  d.nbio_fake.bar.poke(ob(0xDB), kOverrides | 0x55);
  CHECK(d.bringup.late_init().ok && d.ihb.status() == IhBlockStatus::kOk);
  CHECK(d.reg(0xDB) == 0x55 && bits(d.reg(0xE9), 0, 0) == 1 && bits(d.reg(0xE9), 16, 16) == 1 && bits(d.reg(0xE9), 2, 2) == 1);
  // Suspend turns it off first: the overrides forced on, MEM_POWER_CTRL_EN off; the rings disabled.
  CHECK(d.bringup.suspend().ok && !d.ihb.enabled() && bits(d.reg(0x80), 0, 0) == 0 && d.reg(0x84) == 0);
  CHECK(d.reg(0xDB) == (kOverrides | 0x55) && bits(d.reg(0xE9), 0, 0) == 0 && bits(d.reg(0xE9), 16, 16) == 0);
  CHECK(bits(d.reg(0xE9), 2, 2) == 1);   // the deep-sleep selection stays
  // Resume: 14.3 again on the same rings and memory.
  CHECK(d.bringup.resume().ok && d.ihb.enabled() && d.reg(0x81) == static_cast<uint32_t>(r0 >> 8) && d.bus.calls == 2);
  CHECK(d.memory.buffers() == 3);

  // Teardown: the rings and their slots go at hardware fini, the memory at software fini.
  d.bringup.fini();
  CHECK(!d.ihb.enabled() && d.ihb.ring0() == nullptr && d.ihb.ring1() == nullptr && !d.ihb.ring0_memory().valid());
  CHECK(!d.memory.ready() && d.arena.live_device_allocations() == 0);
  CHECK(d.ihb.resume() == false && d.ihb.status() == IhBlockStatus::kNotReady);
}

void test_sram_gating() {
  Device d;
  CHECK(d.bringup.init().ok);
  // The 14.3 enable sequence: enables cleared, deep sleep set (light sleep and shut down off), enables set again.
  constexpr uint32_t kMem = 0xE9;
  d.nbio_fake.bar.poke(ob(kMem), 0x00020002u | 0x00080008u);   // light-sleep and shut-down bits on, enables off
  d.ihb.set_power_gating(true);
  CHECK(d.ihb.status() == IhBlockStatus::kOk);
  const std::vector<uint64_t> writes = d.nbio_fake.bar.writes_to(ob(kMem));
  CHECK(writes.size() == 3);
  if (writes.size() == 3) {
    const uint32_t last = static_cast<uint32_t>(writes[2]);
    CHECK((last & 1) && (last & (1u << 16)) && (static_cast<uint32_t>(writes[0]) & 0x10001u) == 0);
    // Off: only the two control enables cleared; the sleep selection kept.
    d.ihb.set_power_gating(false);
    CHECK(d.reg(kMem) == (last & ~0x10001u) && d.ihb.status() == IhBlockStatus::kOk);
    // Already off: nothing written.
    const size_t n = d.nbio_fake.bar.writes_to(ob(kMem)).size();
    d.ihb.set_power_gating(false);
    CHECK(d.nbio_fake.bar.writes_to(ob(kMem)).size() == n);
    d.ihb.set_power_gating(true);
    CHECK(d.reg(kMem) == last);
  }
  d.bringup.fini();
  CHECK(d.arena.live_device_allocations() == 0);
}

void test_apu_bus_addresses() {
  Device d(Chip::kStrixPoint, NbioModel::kNbio711, v(6, 1, 0), false);
  d.common_config.init.nbio = v(7, 11, 0);
  CHECK(d.bringup.init().ok && d.ihb.enabled());
  // One ring, bus-addressed (no PSP load): its address is the buffer's bus address, the pointer copies right after the ring.
  CHECK(!d.ihb.plan().has_ring1 && d.ihb.ring1() == nullptr && !d.ihb.ring1_memory().valid() && d.memory.buffers() == 2);
  CHECK(d.ihb.ring0()->bus_address() && d.ihb.ring0()->gpu_address() == d.ihb.ring0_memory().bus);
  CHECK(d.ihb.ring0()->wptr_address() == d.ihb.ring0_memory().bus + 256 * 1024);
  CHECK(d.ihb.ring0_memory().cpu.size() >= 256 * 1024 + 8);
  // OSSSYS 6.1: IH_RB_BASE at 0x83, MC_SPACE 2 (bus address).
  CHECK(d.reg(0x83) == static_cast<uint32_t>(d.ihb.ring0_memory().bus >> 8) && bits(d.reg(0x80), 28, 30) == 2);
  d.bringup.fini();
  CHECK(d.arena.live_device_allocations() == 0);
}

void test_failures() {
  {  // An OSSSYS without a layout: refused at software init, nothing allocated for the IH.
    Device d(Chip::kNavi31, NbioModel::kNbio43, v(6, 4, 0));
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 2 && d.ihb.status() == IhBlockStatus::kUnsupported);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // No write-back page: hardware init refused before any IH write.
    Device d;
    d.platform.make_writeback = false;
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.block == 2 && d.ihb.status() == IhBlockStatus::kNoWriteback && d.ihb.ring0() == nullptr);
    CHECK(d.nbio_fake.bar.writes_to(ob(0x80)).empty());
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // A full write-back page: ring 0 cannot take its two slots.
    Device d;
    d.platform.fill_slots = amd_core::AmdCoreWriteback::kSlots;
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.block == 2 && d.ihb.status() == IhBlockStatus::kNoWriteback && d.ihb.ring0() == nullptr);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // Room for ring 0 only: ring 1 fails and ring 0's slots are given back.
    Device d;
    d.platform.fill_slots = amd_core::AmdCoreWriteback::kSlots - 2;
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && d.ihb.status() == IhBlockStatus::kNoWriteback && d.ihb.ring0() == nullptr && d.ihb.ring1() == nullptr);
    CHECK(d.platform.wb.has_value() && d.platform.wb->allocate().has_value() && d.platform.wb->allocate().has_value());
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // Bus mastering fails: 14.3 stops, the rings are dropped, the block reports the IH status.
    Device d;
    d.bus.ok = false;
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && d.ihb.status() == IhBlockStatus::kIh && d.ihb.ih_status() == IhStatus::kBusMaster && !d.ihb.enabled());
    CHECK(d.ihb.ring0() == nullptr && bits(d.reg(0x80), 0, 0) == 0);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // Stages out of order, outside the sequencer.
    Device d;
    CHECK(!d.ihb.hw_init() && d.ihb.status() == IhBlockStatus::kNotReady);
    CHECK(!d.ihb.suspend() && !d.ihb.resume() && d.ihb.status() == IhBlockStatus::kNotReady);
    CHECK(!d.ihb.sw_init() && d.ihb.status() == IhBlockStatus::kMemory && d.ihb.memory_status() == MemoryStatus::kNotReady);
    d.ihb.hw_fini();
    d.ihb.sw_fini();
  }
  {  // A second software init without a fini is refused.
    Device d;
    CHECK(d.bringup.init().ok);
    CHECK(!d.ihb.sw_init() && d.ihb.status() == IhBlockStatus::kNotReady && !d.ihb.hw_init());
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // A fresh start after a teardown works again.
    Device d;
    CHECK(d.bringup.init().ok);
    d.bringup.fini();
    CHECK(d.bringup.init().ok && d.ihb.enabled() && d.memory.buffers() == 3);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {  // The GTT memory is full when the IH's software init runs: nothing is kept.
    Device d;
    CHECK(d.common.sw_init() && d.gmc.sw_init());
    std::vector<GttBuffer> held;
    GttBuffer b;
    while (d.memory.allocate(4096, &b) == MemoryStatus::kOk) held.push_back(b);
    CHECK(!d.ihb.sw_init() && d.ihb.status() == IhBlockStatus::kMemory && d.ihb.memory_status() == MemoryStatus::kNoMemory);
    // One buffer free: ring 0 fits, ring 1 does not, and ring 0's memory is given back.
    CHECK(d.memory.release(held.back()) == MemoryStatus::kOk);
    held.pop_back();
    const uint32_t before = d.memory.buffers();
    CHECK(!d.ihb.sw_init() && d.ihb.status() == IhBlockStatus::kMemory && d.memory.buffers() == before && !d.ihb.ring0_memory().valid());
    for (const GttBuffer& h : held) CHECK(d.memory.release(h) == MemoryStatus::kOk);
    d.gmc.sw_fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
}

// Allocation failure at every index of the whole bring-up: every failure undone, nothing left.
void test_allocation_failures() {
  uint32_t failures = 0;
  for (uint32_t i = 0; i < 64; ++i) {
    Device d;
    d.arena.fail_after(i);
    const amd_core::BringUpResult r = d.bringup.init();
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
    if (r.ok) break;
    ++failures;
  }
  CHECK(failures > 0 && failures < 64);
}

}  // namespace

int main() {
  test_discrete();
  test_sram_gating();
  test_apu_bus_addresses();
  test_failures();
  test_allocation_failures();
  if (g_failed) {
    printf("AmdNavi3xIhBlockTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xIhBlockTest: all passed\n");
  return 0;
}
