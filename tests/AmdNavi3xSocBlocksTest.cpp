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

// Host test of the kernel GPU memory (AmdNavi3xMemory: GART table, scratch and dummy pages, GTT buffers; Navi3x.md 9.1 to 9.3) and of the
// COMMON and GMC blocks (7.1 steps 1 and 2, 7.2) driven through AmdCore's bring-up sequencer over register models of NBIO 4.3 and
// MMHUB 3.0.0: the placement rules, every refusal, the PTE values, release and rebind, the TLB flush after a change, allocation failure at
// every index, slot and GART-space exhaustion, concurrent allocation, then init / late init / suspend / resume / teardown with the
// register state after each, and a failure at each stage with the exact undo.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi3xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSocBlocks.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::DmaArena;
using drivertest::FakeAmdNavi3xNbio;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace hub = hardware::amd_navi3x::reg::hub;
namespace amd_core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kVramMc = 0x0000008000000000ull;
constexpr uint64_t kVramBytes = 1ull << 30;
constexpr uint64_t kGartStart = 0x00007FFF00000000ull;
constexpr uint64_t kGartBytes = 512ull << 20;
constexpr uint64_t kVisible = 4ull << 20;

amd_core::McLayout layout(uint64_t gart_bytes = kGartBytes) {
  amd_core::McLayout l;
  l.vram_start = kVramMc;
  l.vram_end = kVramMc + kVramBytes - 1;
  l.gart_start = kGartStart;
  l.gart_bytes = gart_bytes;
  l.gart_end = kGartStart + gart_bytes - 1;
  return l;
}

struct Tlb final : IGartTlbFlush {
  std::atomic<int> calls{0};
  bool ok = true;
  bool flush_gart_tlb() override {
    ++calls;
    return ok;
  }
};

struct MemRig {
  DmaArena arena;
  std::vector<uint8_t> vram = std::vector<uint8_t>(kVisible, 0xAA);
  AmdNavi3xMemory memory{arena};
  KernelMemoryConfig config(uint64_t reserved = 0x2345, uint64_t gart_bytes = kGartBytes) {
    KernelMemoryConfig c;
    c.layout = layout(gart_bytes);
    c.vram.fb_base = kVramMc;
    c.vram.fb_offset = 0x0000000800000000ull;
    c.vram.vram_bytes = kVramBytes;
    c.vram_cpu = ByteView(vram.data(), vram.size());
    c.reserved_bytes = reserved;
    return c;
  }
};

bool all_zero(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    if (p[i]) return false;
  }
  return true;
}

void test_memory_placement() {
  MemRig r;
  CHECK(r.memory.allocate(4096, nullptr) == MemoryStatus::kNotReady);
  CHECK(r.memory.init(r.config()) == MemoryStatus::kOk && r.memory.ready());
  // The table at the first 64 KiB boundary after the reservation, 1 MiB long (512 MiB / 4 KiB x 8); the scratch page right after.
  CHECK(r.memory.gart_table_offset() == 0x10000 && r.memory.gart_table_mc() == kVramMc + 0x10000);
  CHECK(r.memory.gart_base_pde() == ((kVramMc + 0x10000) | 1));
  CHECK(r.memory.scratch_offset() == 0x10000 + (1u << 20));
  CHECK(r.memory.scratch_physical() == 0x0000000800000000ull + 0x10000 + (1u << 20));
  CHECK(r.memory.gart()->pages() == kGartBytes / 4096);
  CHECK(all_zero(r.vram.data() + 0x10000, (1u << 20) + 4096));
  CHECK(r.vram[0xFFFF] == 0xAA && r.vram[0x10000 + (1u << 20) + 4096] == 0xAA);   // nothing outside the two is touched
  CHECK(r.memory.dummy_page_bus() != 0 && (r.memory.dummy_page_bus() & 0xFFF) == 0);
  CHECK(r.arena.device_range_ok(r.memory.dummy_page_bus(), 4096) && r.arena.live_device_allocations() == 1);
  // 9.1: VALID | SYSTEM | SNOOPED | READABLE | WRITEABLE | EXECUTABLE with MTYPE UC (3 in bits 50:48).
  const uint64_t f = r.memory.gart_flags();
  CHECK((f & amd_core::pte::kValid) && (f & amd_core::pte::kSystem) && (f & amd_core::pte::kSnooped) && (f & amd_core::pte::kReadable) &&
        (f & amd_core::pte::kWriteable) && (f & amd_core::pte::kExecutable) && ((f >> 48) & 7) == 3);
  // The hub configuration of 9.3 / 9.4.
  amd_core::PageTableGeometry g;
  g.levels = 4;
  HubEnableConfig h;
  CHECK(r.memory.hub_config(g, false, &h));
  CHECK(h.fb_start == kVramMc && h.fb_end == kVramMc + kVramBytes - 1 && h.gart_start == kGartStart && h.gart_end == kGartStart + kGartBytes - 1);
  CHECK(h.gart_pde == r.memory.gart_base_pde() && h.scratch_page == r.memory.scratch_physical() && h.dummy_page_bus == r.memory.dummy_page_bus());
  CHECK(h.agp_start == amd_core::kAgpDisabledStart && h.no_retry && h.geometry.levels == 4 && !h.sriov);
  // A second init is refused; fini gives everything back; init works again.
  CHECK(r.memory.init(r.config()) == MemoryStatus::kBadConfig);
  r.memory.fini();
  CHECK(!r.memory.ready() && r.arena.live_device_allocations() == 0 && !r.memory.hub_config(g, false, &h));
  CHECK(r.memory.init(r.config(0)) == MemoryStatus::kOk && r.memory.gart_table_offset() == 0);
  r.memory.fini();
  CHECK(r.memory.init(r.config(0x10000)) == MemoryStatus::kOk && r.memory.gart_table_offset() == 0x10000);
}

void test_memory_refusals() {
  MemRig r;
  KernelMemoryConfig c = r.config();
  c.layout.gart_bytes = 0;
  CHECK(r.memory.init(c) == MemoryStatus::kBadConfig);
  c = r.config();
  c.layout.gart_start += 0x800;   // unaligned
  c.layout.gart_end += 0x800;
  CHECK(r.memory.init(c) == MemoryStatus::kBadConfig);
  c = r.config();
  c.layout.gart_end -= 4096;       // window and size disagree
  CHECK(r.memory.init(c) == MemoryStatus::kBadConfig);
  c = r.config();
  c.layout.vram_end = c.layout.vram_start - 1;
  CHECK(r.memory.init(c) == MemoryStatus::kBadConfig);
  c = r.config();
  c.vram_cpu = ByteView();
  CHECK(r.memory.init(c) == MemoryStatus::kBadConfig);
  c = r.config();
  c.layout.vram_end = c.layout.vram_start + kVisible / 2 - 1;   // a CPU view larger than VRAM
  CHECK(r.memory.init(c) == MemoryStatus::kBadConfig);
  // No room: the reservation covers the view; the table and page do not fit after it.
  CHECK(r.memory.init(r.config(kVisible)) == MemoryStatus::kNoRoom);
  CHECK(r.memory.init(r.config(kVisible - (1u << 20))) == MemoryStatus::kNoRoom);
  CHECK(r.memory.init(r.config(kVisible - (1u << 20) - 0x10000)) == MemoryStatus::kOk);   // exactly fits: table + page at the top
  CHECK(r.memory.scratch_offset() + 4096 <= kVisible);
  r.memory.fini();
  // The dummy page allocation fails: nothing stays.
  r.arena.fail_after(0);
  CHECK(r.memory.init(r.config()) == MemoryStatus::kNoMemory && !r.memory.ready() && r.arena.live_device_allocations() == 0);
  r.arena.clear_failures();
  CHECK(r.vram[0x10000] == 0xAA);   // nothing written on a refusal
}

void test_memory_buffers() {
  MemRig r;
  Tlb tlb;
  CHECK(r.memory.init(r.config()) == MemoryStatus::kOk);
  GttBuffer a;
  CHECK(r.memory.allocate(0, &a) == MemoryStatus::kBadConfig && !a.valid());
  CHECK(r.memory.allocate(3 * 4096 + 1, &a) == MemoryStatus::kOk && a.valid());
  CHECK(a.cpu.size() == 4 * 4096 && a.gpu == kGartStart && a.bus == reinterpret_cast<uint64_t>(a.cpu.data()));
  CHECK(r.arena.device_range_ok(a.bus, a.cpu.size()) && all_zero(a.cpu.data(), a.cpu.size()));
  const amd_core::AmdCoreGart* gart = r.memory.gart();
  for (uint64_t i = 0; i < 4; ++i) CHECK(gart->entry(i) == ((a.bus + i * 4096) | r.memory.gart_flags()));
  CHECK(gart->entry(4) == 0 && r.memory.buffers() == 1 && r.memory.gart_pages_used() == 4);
  // The entries are in the VRAM table, little-endian.
  uint64_t raw = 0;
  memcpy(&raw, r.vram.data() + r.memory.gart_table_offset() + 8, 8);
  CHECK(raw == ((a.bus + 4096) | r.memory.gart_flags()));
  // A flush after every change once the hubs run.
  r.memory.set_tlb(&tlb);
  GttBuffer b;
  CHECK(r.memory.allocate(4096, &b) == MemoryStatus::kOk && b.gpu == kGartStart + 4 * 4096 && tlb.calls == 1);
  CHECK(r.memory.release(a) == MemoryStatus::kOk && tlb.calls == 2);
  for (uint64_t i = 0; i < 4; ++i) CHECK(gart->entry(i) == 0);
  CHECK(r.memory.release(a) == MemoryStatus::kUnknown && tlb.calls == 2);   // twice
  GttBuffer forged = b;
  forged.gpu += 4096;
  CHECK(r.memory.release(forged) == MemoryStatus::kUnknown);
  forged = b;
  forged.id = 1000;
  CHECK(r.memory.release(forged) == MemoryStatus::kUnknown);
  // The freed GART space is reused first-fit.
  GttBuffer c;
  CHECK(r.memory.allocate(2 * 4096, &c) == MemoryStatus::kOk && c.gpu == kGartStart);
  // A failed flush: the buffer is kept and bound; the caller decides.
  tlb.ok = false;
  GttBuffer d;
  CHECK(r.memory.allocate(4096, &d) == MemoryStatus::kTlb && d.valid() && r.memory.buffers() == 3);
  CHECK(gart->entry((d.gpu - kGartStart) / 4096) == (d.bus | r.memory.gart_flags()));
  tlb.ok = true;
  // Rebind writes the entries again after VRAM was lost.
  memset(r.vram.data() + r.memory.gart_table_offset(), 0, 1u << 20);
  CHECK(r.memory.rebind() == MemoryStatus::kOk);
  CHECK(gart->entry(0) == (c.bus | r.memory.gart_flags()) && gart->entry(4) == (b.bus | r.memory.gart_flags()));
  CHECK(gart->entry(1) == ((c.bus + 4096) | r.memory.gart_flags()));
  tlb.ok = false;
  CHECK(r.memory.rebind() == MemoryStatus::kTlb);
  tlb.ok = true;
  // fini releases every buffer and clears its entries.
  r.memory.fini();
  CHECK(r.arena.live_device_allocations() == 0 && r.memory.buffers() == 0);
  CHECK(all_zero(r.vram.data() + 0x10000, 1u << 20));
  CHECK(r.memory.release(b) == MemoryStatus::kNotReady && r.memory.rebind() == MemoryStatus::kNotReady);
}

void test_memory_exhaustion() {
  MemRig r;
  CHECK(r.memory.init(r.config(0, 64 * 4096)) == MemoryStatus::kOk);   // a 64-page GART
  GttBuffer big;
  CHECK(r.memory.allocate(65 * 4096, &big) == MemoryStatus::kNoRoom && r.arena.live_device_allocations() == 1);
  CHECK(r.memory.allocate(64 * 4096, &big) == MemoryStatus::kOk);
  GttBuffer one;
  CHECK(r.memory.allocate(1, &one) == MemoryStatus::kNoRoom);
  CHECK(r.memory.release(big) == MemoryStatus::kOk);
  // Slots: kMaxBuffers buffers at most.
  std::vector<GttBuffer> all(AmdNavi3xMemory::kMaxBuffers);
  for (GttBuffer& b : all) CHECK(r.memory.allocate(1, &b) == MemoryStatus::kOk);
  CHECK(r.memory.allocate(1, &one) == MemoryStatus::kNoMemory);
  for (GttBuffer& b : all) CHECK(r.memory.release(b) == MemoryStatus::kOk);
  CHECK(r.memory.gart_pages_used() == 0 && r.arena.live_device_allocations() == 1);
  // Allocation failure: nothing kept, the GART space given back (the next buffer gets the same address).
  r.arena.fail_after(0);
  CHECK(r.memory.allocate(4096, &one) == MemoryStatus::kNoMemory && r.memory.buffers() == 0);
  r.arena.clear_failures();
  CHECK(r.memory.allocate(4096, &one) == MemoryStatus::kOk && one.gpu == kGartStart);
}

void test_memory_threads() {
  MemRig r;
  Tlb tlb;
  CHECK(r.memory.init(r.config()) == MemoryStatus::kOk);
  r.memory.set_tlb(&tlb);
  std::atomic<int> errors{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&r, &errors, t] {
      for (int i = 0; i < 200; ++i) {
        GttBuffer b;
        const uint64_t bytes = 4096u * (1u + static_cast<uint32_t>((t + i) % 5));
        if (r.memory.allocate(bytes, &b) != MemoryStatus::kOk) {
          ++errors;
          continue;
        }
        const amd_core::AmdCoreGart* gart = r.memory.gart();
        if (gart->entry((b.gpu - kGartStart) / 4096) != (b.bus | r.memory.gart_flags())) ++errors;
        b.cpu[0] = static_cast<uint8_t>(t);
        if (r.memory.release(b) != MemoryStatus::kOk) ++errors;
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(errors == 0 && r.memory.buffers() == 0 && r.memory.gart_pages_used() == 0 && tlb.calls == 8 * 200 * 2);
  CHECK(all_zero(r.vram.data() + r.memory.gart_table_offset(), 1u << 20));
  r.memory.fini();
  CHECK(r.arena.live_device_allocations() == 0);
}

// --- Blocks ----------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kMmBases[2] = {0x1A000, 0x1B000};
constexpr uint32_t kHdpBases[1] = {0x0F20};
constexpr uint64_t kHubBar = 0x100000;
constexpr uint64_t kDeviceVisible = 8ull << 20;

struct Hdp final : IHdpFlush {
  int calls = 0;
  bool flush_hdp() override {
    ++calls;
    return true;
  }
};

struct Platform final : amd_core::IBringUpPlatform {
  std::vector<int> log;
  int fail_at = -1;
  bool step(int id) {
    log.push_back(id);
    return id != fail_at;
  }
  bool allocate_mc_scratch_page() override { return step(1); }
  bool after_gmc_hw_init() override { return step(2); }
  bool create_ib_pools() override { return step(3); }
  bool allocate_firmware_buffer() override { return step(4); }
  bool load_smu_firmware() override { return step(5); }
  bool finish_init() override { return step(6); }
  bool record_reset_magic() override { return step(7); }
  bool restore_partition_mode() override { return step(8); }
  void undo_gmc_steps() override { log.push_back(9); }
};

struct Device {
  FakeAmdNavi3xNbio nbio_fake{NbioModel::kNbio43};
  FakeDriverTime time;
  amd_core::AmdCoreMmio mmio{nbio_fake.bar, time};
  AmdNavi3xNbio nbio{mmio, NbioModel::kNbio43, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6)};
  RegisterModel hdp_regs{"hdp", 0x10000};
  GatingBlock hdp_block{hdp_regs, ArrayView<const uint32_t>(kHdpBases, 1), IpVersion{6, 0, 0}};
  RegisterModel hub_regs{"mmhub", kHubBar};
  AmdNavi3xHub mmhub{hub_regs, hub::kMmhub3_0_0, HubKind::kMm, ArrayView<const uint32_t>(kMmBases, 2)};
  RegisterModel gfx_regs{"gfxhub", kHubBar};
  AmdNavi3xHub gfxhub{gfx_regs, hub::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(reg::kGcSegmentBase, 2)};
  DmaArena arena;
  std::vector<uint8_t> vram = std::vector<uint8_t>(kDeviceVisible, 0x55);
  AmdNavi3xMemory memory{arena};
  Hdp hdp;
  CommonBlockConfig common_config;
  GmcBlockConfig gmc_config;
  AmdNavi3xCommonBlock common{nbio, common_config};
  AmdNavi3xGmcBlock gmc{mmhub, memory, hdp, time, gmc_config};
  Platform platform;
  amd_core::IAmdBlock* list[2] = {&common, &gmc};
  amd_core::AmdCoreBringUp bringup{ArrayView<amd_core::IAmdBlock* const>(list, 2), platform, true, false};

  Device() {
    CHECK(nbio.configure_indirect() == NbioStatus::kOk);   // the owner names the pair before the bring-up (B2)
    const ChipInfo& chip = chip_info(Chip::kNavi31);
    common_config.chip = &chip;
    common_config.init.nbio = {4, 3, 0};
    common_config.init.discrete = true;
    common_config.doorbell_bus = 0x0000007FE0000000ull;
    common_config.hdp = &hdp_block;
    gmc_config.chip = &chip;
    gmc_config.gc = {11, 0, 0};
    gmc_config.vram_mib = 16384;
    gmc_config.plan.gc = {11, 0, 0};
    gmc_config.vram_cpu = ByteView(vram.data(), vram.size());
    gmc_config.reserved_bytes = 0x300000;   // the firmware's scan-out buffer
    // The MMHUB view of VRAM (9.2): FB_BASE 0x8000 << 24, FB_OFFSET 0.
    hub_regs.poke(mm_at(hub::kMmhub3_0_0.fb_location_base), 0x00008000);
    hub_regs.poke(mm_at(hub::kMmhub3_0_0.fb_offset), 0);
    acknowledge(hub_regs, hub::kMmhub3_0_0, mmhub, kMmBases);
    acknowledge(gfx_regs, hub::kGfxhub3_0, gfxhub, reg::kGcSegmentBase);
  }
  static uint64_t at(const uint32_t* bases, hub::HubReg r, uint32_t extra = 0) { return (uint64_t{bases[r.segment]} + r.index + extra) * 4; }
  uint64_t mm_at(hub::HubReg r, uint32_t extra = 0) const { return at(kMmBases, r, extra); }
  static void acknowledge(RegisterModel& regs, const hub::HubTable& t, const AmdNavi3xHub& h, const uint32_t* bases) {
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      regs.poke(at(bases, t.eng0_ack, e * h.engine_stride()), 0xFFFF);
      // Reading the semaphore takes it (1 = acquired): the model hands it out on every read.
      if (t.eng0_sem.present) regs.define(at(bases, t.eng0_sem, e * h.engine_stride())).on_read([](uint64_t) -> uint64_t { return 1; });
    }
  }
  uint32_t nb(reg::Reg r) { return nbio_fake.value(r); }
  uint32_t mm(hub::HubReg r, uint32_t extra = 0) { return static_cast<uint32_t>(hub_regs.peek(mm_at(r, extra))); }
  size_t mm_flushes() { return hub_regs.writes_to(mm_at(hub::kMmhub3_0_0.eng0_req, kDriverEngine * mmhub.engine_stride())).size(); }
};

void test_bringup() {
  Device d;
  const NbioRegisters& n = d.nbio_fake.regs;
  d.nbio_fake.set(n.epf2_strap2, 0xFFFFFFFF);
  const amd_core::BringUpResult init = d.bringup.init();
  CHECK(init.ok);
  // The platform steps of AmdCore 7.3 around the blocks.
  CHECK((d.platform.log == std::vector<int>{1, 2, 3, 4, 5, 6}));
  // COMMON (7.2 steps 2 to 4): the NBIO 4.3 strap, the HDP remap, the doorbell aperture.
  CHECK(d.nb(n.remap_mem_flush) == 0x7F000 && d.nb(n.remap_reg_flush) == 0x7F004 && (d.nb(n.doorbell_aper_en) & 1));
  CHECK(d.common.hdp_policy().remapped && !d.common.selfring_on() && d.nb(n.selfring_cntl) == 0);
  // GMC: VRAM at 0x8000 << 24, 16 GiB; the GART table after the reservation; the MMHUB enabled with those windows.
  CHECK(d.gmc.vram().fb_base == kVramMc && d.gmc.vram().vram_bytes == 16384ull << 20 && d.gmc.enabled());
  CHECK(d.memory.ready() && d.memory.gart_table_offset() == 0x300000 && d.gmc.hub_config().gart_pde == d.memory.gart_base_pde());
  CHECK(d.gmc.geometry().levels == 4 && d.gmc.hub_config().fb_start == kVramMc);
  CHECK((d.mm(hub::kMmhub3_0_0.context0_cntl) & 1) && d.mm(hub::kMmhub3_0_0.l2_cntl3) != 0);
  CHECK(d.mm(hub::kMmhub3_0_0.eng0_req, kDriverEngine * d.mmhub.engine_stride()) == invalidate_request(0) && d.hdp.calls >= 1);
  // A GTT buffer now: its entries written and the MMHUB's VMID 0 flushed.
  const size_t before = d.mm_flushes();
  GttBuffer ring;
  CHECK(d.memory.allocate(64 * 1024, &ring) == MemoryStatus::kOk && d.mm_flushes() == before + 1);
  // With the GFXHUB joined: skipped while GC is powered down, flushed once it is up.
  d.gmc.set_gfxhub(&d.gfxhub);
  const uint64_t gfx_req = Device::at(reg::kGcSegmentBase, hub::kGfxhub3_0.eng0_req, kDriverEngine * d.gfxhub.engine_stride());
  GttBuffer mqd;
  CHECK(d.memory.allocate(4096, &mqd) == MemoryStatus::kOk && d.gfx_regs.writes_to(gfx_req).empty());
  d.gmc.set_gc_powered(true);
  CHECK(d.memory.release(mqd) == MemoryStatus::kOk && d.gfx_regs.writes_to(gfx_req).size() == 1);

  // Late init: the self-ring aperture (7.2 step 5), the MMHUB fault interrupts; then the gating.
  CHECK(d.bringup.late_init().ok);
  CHECK(d.common.selfring_on() && d.nb(n.selfring_low) == 0xE0000000u && d.nb(n.selfring_high) == 0x7F && d.nb(n.selfring_cntl) == 3);
  CHECK((d.mm(hub::kMmhub3_0_0.context1_cntl) & 0x7FFF00u) != 0 && d.bringup.gating_on());
  CHECK(d.common.status() == BlockStatus::kOk && d.gmc.status() == BlockStatus::kOk);

  // Suspend: the apertures off, the MMHUB disabled, no flush hook; the GART memory stays.
  CHECK(d.bringup.suspend().ok);
  CHECK(d.nb(n.selfring_cntl) == 0 && (d.nb(n.doorbell_aper_en) & 1) == 0 && !d.gmc.enabled());
  CHECK((d.mm(hub::kMmhub3_0_0.context0_cntl) & 1) == 0 && d.mm(hub::kMmhub3_0_0.l2_cntl3) == 0);
  CHECK(d.memory.ready() && d.memory.buffers() == 1);
  // VRAM was lost in the sleep: resume writes the entries again.
  memset(d.vram.data() + d.memory.gart_table_offset(), 0, 1u << 20);
  CHECK(d.bringup.resume().ok);
  CHECK(d.memory.gart() && d.memory.gart()->entry(0) == (ring.bus | d.memory.gart_flags()) && d.gmc.enabled() && d.common.selfring_on());
  CHECK((d.nb(n.doorbell_aper_en) & 1) && (d.mm(hub::kMmhub3_0_0.context0_cntl) & 1));

  // Teardown: hardware fini in reverse, the GMC steps, software fini: no memory left.
  CHECK(d.memory.release(ring) == MemoryStatus::kOk);
  d.bringup.fini();
  CHECK(d.platform.log.back() == 9 && !d.memory.ready() && d.arena.live_device_allocations() == 0);
  CHECK(d.nb(n.selfring_cntl) == 0 && (d.nb(n.doorbell_aper_en) & 1) == 0 && (d.mm(hub::kMmhub3_0_0.context0_cntl) & 1) == 0);
}

void test_bringup_failures() {
  {
    // The MMHUB reads all-ones (device lost): GMC's software init fails before any memory is taken.
    Device d;
    d.hub_regs.poke(d.mm_at(hub::kMmhub3_0_0.fb_location_base), 0xFFFFFFFF);
    d.hub_regs.poke(d.mm_at(hub::kMmhub3_0_0.fb_offset), 0xFFFFFFFF);
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 1);
    CHECK(d.gmc.status() == BlockStatus::kHub && d.gmc.hub_status() == HubStatus::kDeviceLost);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0 && d.hub_regs.write_count() == 0);
  }
  {
    // The visible VRAM is used up by the reservation: no room for the table.
    Device d;
    d.gmc_config.reserved_bytes = kDeviceVisible - 0x1000;
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 1 && d.gmc.memory_status() == MemoryStatus::kNoRoom);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0);
  }
  {
    // The dummy page cannot be allocated (allocation failure at the only index the bring-up allocates at).
    Device d;
    d.arena.fail_after(0);
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.block == 1 && d.gmc.memory_status() == MemoryStatus::kNoMemory);
    d.bringup.fini();
    d.arena.clear_failures();
    CHECK(d.arena.live_device_allocations() == 0);
    // And it succeeds once the allocation does.
    CHECK(d.bringup.init().ok);
    d.bringup.fini();
  }
  {
    // A virtual function: COMMON refuses at software init, nothing is written.
    Device d;
    d.common_config.init.sriov = true;
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 0 && d.common.status() == BlockStatus::kVirtualFunction);
    d.bringup.fini();
    CHECK(d.nbio_fake.total_writes() == 0 && d.hub_regs.write_count() == 0);
  }
  {
    // COMMON's hardware init fails (NBIO 7.11.4 has no doorbell aperture register): GMC never runs its hardware init.
    Device d;
    d.common_config.init.nbio = {4, 3, 0};
    FakeAmdNavi3xNbio other(NbioModel::kNbif631);
    amd_core::AmdCoreMmio mmio(other.bar, d.time);
    AmdNavi3xNbio nbio(mmio, NbioModel::kNbif631, ArrayView<const uint32_t>(FakeAmdNavi3xNbio::kBases, 6));
    AmdNavi3xCommonBlock common(nbio, d.common_config);
    amd_core::IAmdBlock* list[2] = {&common, &d.gmc};
    amd_core::AmdCoreBringUp bringup(ArrayView<amd_core::IAmdBlock* const>(list, 2), d.platform, true, false);
    const amd_core::BringUpResult r = bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kSwInit && r.block == 0);   // COMMON's hardware init runs with the software init
    CHECK(common.status() == BlockStatus::kNbio && common.nbio_status() == NbioStatus::kAbsent && other.total_writes() == 0);
    CHECK(!d.gmc.enabled() && d.hub_regs.writes_to(d.mm_at(hub::kMmhub3_0_0.l2_cntl3)).empty());
    bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0 && !d.memory.ready());
  }
  {
    // The MMHUB enable times out (no engine acknowledges): the hub is disabled again, the memory released at teardown.
    Device d;
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      d.hub_regs.poke(d.mm_at(hub::kMmhub3_0_0.eng0_ack, e * d.mmhub.engine_stride()), 0);
    }
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kGmcSteps && r.block == 1);   // GMC's hardware init is one of the GMC steps
    CHECK(d.gmc.status() == BlockStatus::kHub && d.gmc.hub_status() == HubStatus::kTimeout && !d.gmc.enabled());
    CHECK((d.mm(hub::kMmhub3_0_0.context0_cntl) & 1) == 0 && d.mm(hub::kMmhub3_0_0.l2_cntl3) == 0);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0 && (d.nb(d.nbio_fake.regs.doorbell_aper_en) & 1) == 0);
  }
  {
    // A platform step fails after GMC's hardware init: the teardown undoes both blocks.
    Device d;
    d.platform.fail_at = 3;
    const amd_core::BringUpResult r = d.bringup.init();
    CHECK(!r.ok && r.stage == amd_core::BringUpStage::kIbPools && r.block == -1);
    d.bringup.fini();
    CHECK(d.arena.live_device_allocations() == 0 && !d.gmc.enabled());
  }
}

void test_gating() {
  Device d;
  CHECK(d.bringup.init().ok);
  // Navi 31 has the HDP LS / SD and BIF flags, MC and ATHUB flags: the gating reaches NBIO and HDP; no MMHUB / ATHUB block given.
  d.common.set_clock_gating(true);
  CHECK(d.common.status() == BlockStatus::kOk && d.hdp_regs.write_count() > 0);
  d.common.set_clock_gating(false);
  CHECK(d.common.status() == BlockStatus::kOk);
  // A HDP block whose version is not HDP 6: reported, the block keeps running.
  GatingBlock bad{d.hdp_regs, ArrayView<const uint32_t>(kHdpBases, 1), IpVersion{5, 0, 0}};
  d.common_config.hdp = &bad;
  d.common.set_clock_gating(true);
  CHECK(d.common.status() == BlockStatus::kGating && d.common.power_status() == PowerStatus::kBadConfig);
  d.gmc.set_clock_gating(true);
  CHECK(d.gmc.status() == BlockStatus::kOk && d.gmc.power_status() == PowerStatus::kNotApplicable);
  d.bringup.fini();
}

}  // namespace

int main() {
  test_memory_placement();
  test_memory_refusals();
  test_memory_buffers();
  test_memory_exhaustion();
  test_memory_threads();
  test_bringup();
  test_bringup_failures();
  test_gating();
  if (g_failed) {
    printf("AmdNavi3xSocBlocksTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xSocBlocksTest: all passed\n");
  return 0;
}
