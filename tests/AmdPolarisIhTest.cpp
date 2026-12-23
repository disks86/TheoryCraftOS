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

// Host test of the GFX8 interrupt ring (docs/Hardware/AMD/VolcanicIslandsPolaris.md section 14, 7.8 "Iceland IH"): the entry, both bring-up
// forms in their exact order, the handling loop with the overflow rule and the re-read of the write pointer, the dispatch by source, the
// memory placement of both forms (with allocation and GART failures), the decoders of the source data, and a device thread writing
// entries while the driver consumes them. The "device" here is the test itself: it writes 16-byte entries into the ring and the write
// pointer into the shadow, as 14.1 says the IH does.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdPolarisGpu.hpp"
#include "FakeAmdPolarisVram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisIh.hpp"

using namespace hardware::amd_polaris;
using fakepolaris::FakeAmdPolarisGpu;
using fakepolaris::FakeAmdPolarisVram;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kDummy = 0x7000;

// The device side: entries into the ring, the write pointer into the shadow.
void device_write_entry(const IhRingConfig& config, uint32_t offset, uint32_t source, uint32_t data, uint32_t ring, uint32_t vmid,
                        uint32_t pasid) {
  const uint32_t words[4] = {source, data, ring | (vmid << 8) | (pasid << 16), 0xDEADBEEF};
  memcpy(config.ring.data() + (offset & (config.ring.size() - 1)), words, sizeof(words));
}
void device_set_wptr(const IhRingConfig& config, uint32_t value) {
  __atomic_store_n(reinterpret_cast<uint32_t*>(config.wptr_shadow.data()), value, __ATOMIC_RELEASE);
}

struct Recorder {
  std::vector<IhEntry> entries;
  IhHandler handler{&Recorder::on_entry, this};
  static void on_entry(void* context, const IhEntry& entry) { static_cast<Recorder*>(context)->entries.push_back(entry); }
};

void test_entry_decode() {
  const IhEntry e = decode_ih_entry(0xFFFFFF00u | 0xB5, 0xF1234567, 0xABCD0712);
  CHECK_EQ(e.source, 0xB5);
  CHECK_EQ(e.data, 0x01234567);
  CHECK_EQ(e.ring, 0x12);
  CHECK_EQ(e.vmid, 0x07);
  CHECK_EQ(e.pasid, 0xABCD);
}

void test_program_tonga() {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris10));
  FakeAmdPolarisVram doorbells(4096);
  AmdPolarisIh ih(access, &doorbells);
  drivertest::DmaArena arena;
  AmdPolarisIhMemory memory;
  CHECK(memory.allocate_tonga(arena, kDummy));
  const IhRingConfig& c = memory.config();
  CHECK_EQ(c.ring.size(), 65536);
  CHECK_EQ(c.wptr_address, c.ring_address + 65536);
  CHECK(c.wptr_shadow.data() == c.ring.data() + 65536);
  CHECK(arena.device_range_ok(c.ring_address, 65536 + 8));   // ring + both shadows in one block
  CHECK(!ih.carrizo_form());
  gpu.poke(reg::kIhRbCntl, reg::kIhRbCntl_RbEnable.mask() | reg::kIhRbCntl_EnableIntr.mask());
  gpu.poke(reg::kInterruptCntl, 0x1 | 0x8 | 0x100);
  CHECK(ih.program(c));
  const std::vector<FakeAmdPolarisGpu::Write> w = gpu.writes();
  const uint32_t cntl = (1u << 31) | (14u << 1) | (1u << 8);
  const FakeAmdPolarisGpu::Write expected[] = {
      {reg::kIhRbCntl, 0},
      {reg::kIhRbRptr, 0},
      {reg::kIhRbWptr, 0},
      {reg::kInterruptCntl2, static_cast<uint32_t>(kDummy >> 8)},
      {reg::kInterruptCntl, 0x100},
      {reg::kIhRbBase, static_cast<uint32_t>(c.ring_address >> 8)},
      {reg::kIhRbCntl, cntl},
      {reg::kIhRbWptrAddrLo, static_cast<uint32_t>(c.wptr_address)},
      {reg::kIhRbWptrAddrHi, static_cast<uint32_t>(c.wptr_address >> 32)},
      {reg::kIhRbRptr, 0},
      {reg::kIhRbWptr, 0},
      {reg::kIhDoorbellRptr, 0x1E8u | (1u << 28)},
  };
  CHECK(w.size() == sizeof(expected) / sizeof(expected[0]));
  for (uint64_t i = 0; i < w.size() && i < sizeof(expected) / sizeof(expected[0]); ++i) {
    CHECK_EQ(w[i].index, expected[i].index);
    CHECK_EQ(w[i].value, expected[i].value);
  }
  gpu.clear_log();
  ih.enable();
  CHECK_EQ(gpu.peek(reg::kIhRbCntl), cntl | 1 | (1u << 17));
  ih.disable();
  CHECK_EQ(gpu.peek(reg::kIhRbCntl), cntl);
  // MSI: RPTR_REARM; no doorbell BAR: the register form.
  AmdPolarisIh plain(access, nullptr);
  IhRingConfig msi = c;
  msi.msi = true;
  gpu.clear_log();
  CHECK(plain.program(msi));
  CHECK(gpu.writes_to(reg::kIhRbCntl).back() == (cntl | (1u << 21)));
  CHECK(gpu.writes_to(reg::kIhDoorbellRptr) == std::vector<uint32_t>{0x1E8u});
  // Bad configurations write nothing.
  gpu.clear_log();
  IhRingConfig bad = c;
  bad.ring = c.ring.first(65536 - 16);
  CHECK(!ih.program(bad));
  bad = c;
  bad.ring_address += 0x80;
  CHECK(!ih.program(bad));
  bad = c;
  bad.wptr_address += 2;
  CHECK(!ih.program(bad));
  bad = c;
  bad.wptr_shadow = ByteView();
  CHECK(!ih.program(bad));
  bad = c;
  bad.dummy_page = 0x7010;
  CHECK(!ih.program(bad));
  bad = c;
  bad.ring = c.ring.first(128);
  CHECK(!ih.program(bad));
  CHECK(gpu.writes().empty());
  // Not programmed: nothing pending, nothing processed.
  AmdPolarisIh idle(access, &doorbells);
  AmdPolarisIhSources sources;
  CHECK(!idle.pending());
  CHECK_EQ(idle.process(sources), 0);
}

void test_program_carrizo(Chip chip) {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu(chip != Chip::Topaz);
  AmdPolarisAccess access(gpu, time, chip_info(chip));
  FakeAmdPolarisVram doorbells(4096);
  AmdPolarisIh ih(access, &doorbells);
  CHECK(ih.carrizo_form());
  drivertest::DmaArena arena;
  FakeAmdPolarisVram table((256ull << 20) / 4096 * 8);
  AmdPolarisGart gart(access, table, 0xF400000000ull, GartPlacement{0xFFF0000000ull, 256ull << 20}, 0x9000);
  CHECK(gart.initialize());
  AmdPolarisIhMemory memory;
  CHECK(memory.allocate_carrizo(arena, gart, kDummy) == VmResult::Done);
  const IhRingConfig& c = memory.config();
  CHECK_EQ(c.ring_address, 0xFFF0000000ull);    // through the GART
  CHECK_EQ(c.wptr_address, 0xFFF0000000ull + 65536);
  CHECK(!c.doorbell);
  CHECK(gart.translate(c.ring_address).has_value() && gart.translate(c.ring_address).value() == reinterpret_cast<uint64_t>(c.ring.data()));
  CHECK(gart.translate(c.wptr_address).has_value() &&
        gart.translate(c.wptr_address).value() == reinterpret_cast<uint64_t>(c.wptr_shadow.data()));
  gpu.poke(reg::kIhCntl, (1u << 0) | (0xFu << 25) | (3u << 8));
  gpu.clear_log();
  IhRingConfig with_msi = c;
  with_msi.msi = true;
  with_msi.doorbell = true;   // ignored: the Carrizo form has no IH doorbell
  CHECK(ih.program(with_msi));
  const std::vector<FakeAmdPolarisGpu::Write> w = gpu.writes();
  const uint32_t cntl = (1u << 31) | (14u << 1) | (1u << 8) | (1u << 16);
  const FakeAmdPolarisGpu::Write expected[] = {
      {reg::kIhRbCntl, 0},
      {reg::kIhCntl, (3u << 8) | (0xFu << 25)},     // ENABLE_INTR cleared
      {reg::kIhRbRptr, 0},
      {reg::kIhRbWptr, 0},
      {reg::kInterruptCntl2, static_cast<uint32_t>(kDummy >> 8)},
      {reg::kInterruptCntl, 0},
      {reg::kIhRbBase, static_cast<uint32_t>(c.ring_address >> 8)},
      {reg::kIhRbWptrAddrLo, static_cast<uint32_t>(c.wptr_address)},
      {reg::kIhRbWptrAddrHi, static_cast<uint32_t>(c.wptr_address >> 32)},
      {reg::kIhRbCntl, cntl},
      {reg::kIhRbRptr, 0},
      {reg::kIhRbWptr, 0},
      {reg::kIhCntl, (3u << 8) | (1u << 4)},        // MC_VMID 0, RPTR_REARM
  };
  CHECK(w.size() == sizeof(expected) / sizeof(expected[0]));
  for (uint64_t i = 0; i < w.size() && i < sizeof(expected) / sizeof(expected[0]); ++i) {
    CHECK_EQ(w[i].index, expected[i].index);
    CHECK_EQ(w[i].value, expected[i].value);
  }
  CHECK(gpu.writes_to(reg::kIhDoorbellRptr).empty());
  ih.enable();
  CHECK_EQ(gpu.peek(reg::kIhCntl) & 1, 1);
  CHECK_EQ(gpu.peek(reg::kIhRbCntl), cntl | 1);
  CHECK_EQ(gpu.peek(reg::kIhRbCntl) & (1u << 17), 0);
  // The read pointer goes to IH_RB_RPTR.
  Recorder recorder;
  AmdPolarisIhSources sources;
  CHECK(sources.add(reg::kSrcSdmaTrap, &recorder.handler));
  device_write_entry(c, 0, reg::kSrcSdmaTrap, 1, 0x5, 0, 0);
  device_set_wptr(c, 16);
  CHECK_EQ(ih.process(sources), 1);
  CHECK_EQ(gpu.peek(reg::kIhRbRptr), 16);
  CHECK_EQ(doorbells.writes(), 0);
  ih.disable();
  CHECK_EQ(gpu.peek(reg::kIhCntl) & 1, 0);
  CHECK_EQ(gpu.peek(reg::kIhRbCntl) & 1, 0);
  memory.release();
  CHECK(!gart.translate(0xFFF0000000ull).has_value());
  CHECK_EQ(arena.live_device_allocations(), 0);

  // Failures leave nothing behind: no memory, and a full GART.
  arena.fail_after(0);
  CHECK(memory.allocate_carrizo(arena, gart, kDummy) == VmResult::OutOfMemory);
  arena.clear_failures();
  const Optional<uint64_t> all = gart.allocate(256ull << 20);
  CHECK(all.has_value());
  CHECK(memory.allocate_carrizo(arena, gart, kDummy) == VmResult::NoSpace);
  CHECK_EQ(arena.live_device_allocations(), 0);
  CHECK(gart.release(all.value()));
  arena.fail_after(0);
  CHECK(!memory.allocate_tonga(arena, kDummy));
  arena.clear_failures();
  CHECK_EQ(arena.live_device_allocations(), 0);
}

struct TongaRig {
  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access{gpu, time, chip_info(Chip::Polaris11)};
  FakeAmdPolarisVram doorbells{4096};
  AmdPolarisIh ih{access, &doorbells};
  drivertest::DmaArena arena;
  AmdPolarisIhMemory memory;
  bool ready = memory.allocate_tonga(arena, kDummy) && ih.program(memory.config());
  const IhRingConfig& c() const { return memory.config(); }
  uint32_t doorbell() { return static_cast<uint32_t>(doorbells.read(0x1E8 * 4, 4)); }
};

void test_handling() {
  TongaRig rig;
  CHECK(rig.ready);
  rig.ih.enable();
  Recorder eop, fault;
  AmdPolarisIhSources sources;
  CHECK(sources.add(reg::kSrcCpEndOfPipe, &eop.handler));
  CHECK(sources.add(reg::kSrcGfxMemProtFault, &fault.handler));
  CHECK(!sources.add(reg::kSrcCpEndOfPipe, &fault.handler));   // one handler per source
  CHECK(!sources.add(300, &fault.handler));
  CHECK(!sources.add(1, nullptr));
  CHECK(!rig.ih.pending());
  device_write_entry(rig.c(), 0, reg::kSrcCpEndOfPipe, 0x10, 0x4 | 1, 0, 0);
  device_write_entry(rig.c(), 16, reg::kSrcGfxMemProtFault, 0x77, 0, 3, 0x42);
  device_write_entry(rig.c(), 32, reg::kSrcCgThermalTrig, 0, 0, 0, 0);
  device_set_wptr(rig.c(), 48);
  CHECK(rig.ih.pending());
  CHECK_EQ(rig.ih.process(sources), 3);
  CHECK(!rig.ih.pending());
  CHECK(eop.entries.size() == 1 && eop.entries[0].data == 0x10 && eop.entries[0].ring == 5);
  CHECK(fault.entries.size() == 1 && fault.entries[0].vmid == 3 && fault.entries[0].pasid == 0x42);
  CHECK_EQ(sources.unhandled(), 1);
  CHECK_EQ(rig.ih.read_pointer(), 48);
  CHECK_EQ(rig.doorbell(), 48);                       // through doorbell 0x1E8
  CHECK(rig.gpu.writes_to(reg::kIhRbRptr).size() == 2);   // only the two zeroes of bring-up
  // Wrap-around: entries at the end of the ring and at its start.
  device_write_entry(rig.c(), 65536 - 16, reg::kSrcCpEndOfPipe, 1, 0, 0, 0);
  device_write_entry(rig.c(), 0, reg::kSrcCpEndOfPipe, 2, 0, 0, 0);
  device_set_wptr(rig.c(), 65536 - 16);
  // rptr 48 -> 65520: (65520 - 48) / 16 entries; refill those slots with EOPs carrying their offset.
  for (uint32_t offset = 48; offset < 65536 - 16; offset += 16) device_write_entry(rig.c(), offset, reg::kSrcCpEndOfPipe, offset, 0, 0, 0);
  eop.entries.clear();
  CHECK_EQ(rig.ih.process(sources), (65536 - 16 - 48) / 16);
  CHECK(!eop.entries.empty() && eop.entries.back().data == 65536 - 32);
  device_set_wptr(rig.c(), 16);
  eop.entries.clear();
  CHECK_EQ(rig.ih.process(sources), 2);
  CHECK(eop.entries.size() == 2 && eop.entries[0].data == 1 && eop.entries[1].data == 2);
  CHECK_EQ(rig.doorbell(), 16);
  // Bits above the offset in the write pointer are not part of it.
  device_write_entry(rig.c(), 16, reg::kSrcCpEndOfPipe, 3, 0, 0, 0);
  device_set_wptr(rig.c(), 32 | (1u << 18) | (1u << 19));
  CHECK_EQ(rig.ih.process(sources), 1);
  CHECK_EQ(rig.ih.read_pointer(), 32);
}

// A handler that, like a device raising a second interrupt meanwhile, adds one more entry while the first is handled.
struct Chained {
  const IhRingConfig* config = nullptr;
  uint32_t seen = 0;
  IhHandler handler{&Chained::on_entry, this};
  static void on_entry(void* context, const IhEntry& entry) {
    Chained* self = static_cast<Chained*>(context);
    ++self->seen;
    if (entry.data == 1) {
      device_write_entry(*self->config, 16, reg::kSrcCpEndOfPipe, 2, 0, 0, 0);
      device_set_wptr(*self->config, 32);
    }
  }
};

void test_reread_and_overflow() {
  {
    TongaRig rig;
    CHECK(rig.ready);
    Chained chained;
    chained.config = &rig.c();
    AmdPolarisIhSources sources;
    CHECK(sources.add(reg::kSrcCpEndOfPipe, &chained.handler));
    device_write_entry(rig.c(), 0, reg::kSrcCpEndOfPipe, 1, 0, 0, 0);
    device_set_wptr(rig.c(), 16);
    CHECK_EQ(rig.ih.process(sources), 2);   // the write pointer moved: handled in the same call
    CHECK_EQ(chained.seen, 2);
    CHECK(rig.doorbells.writes() == 2);     // the read pointer was published after each pass
    CHECK_EQ(rig.doorbell(), 32);
  }
  {
    // Overflow confirmed by the register: everything but the newest entries is dropped, WPTR_OVERFLOW_CLEAR is pulsed.
    TongaRig rig;
    CHECK(rig.ready);
    rig.ih.enable();
    Recorder all;
    AmdPolarisIhSources sources;
    CHECK(sources.add(reg::kSrcCpEndOfPipe, &all.handler));
    for (uint32_t offset = 0; offset < 65536; offset += 16) device_write_entry(rig.c(), offset, reg::kSrcCpEndOfPipe, offset, 0, 0, 0);
    device_set_wptr(rig.c(), 0x100 | 1);
    rig.gpu.poke(reg::kIhRbWptr, 0x100 | 1);
    const uint32_t cntl_before = rig.gpu.peek(reg::kIhRbCntl) & ~(1u << 31);
    rig.gpu.poke(reg::kIhRbCntl, cntl_before);
    rig.gpu.clear_log();
    CHECK(rig.ih.pending());
    const uint32_t handled = rig.ih.process(sources);
    // From 0x110 round to 0x100: the whole ring but one slot.
    CHECK_EQ(handled, 65536 / 16 - 1);
    CHECK(!all.entries.empty() && all.entries.front().data == 0x110 && all.entries.back().data == 0xF0);
    CHECK_EQ(rig.ih.overflows(), 1);
    const std::vector<uint32_t> cntl = rig.gpu.writes_to(reg::kIhRbCntl);
    CHECK(cntl.size() == 2 && cntl[0] == (cntl_before | (1u << 31)) && cntl[1] == cntl_before);
    CHECK_EQ(rig.gpu.read_count(reg::kIhRbWptr), 2);   // confirmed once, then the stale shadow bit is checked against the cleared register
  }
  {
    // An overflow bit that never clears (a broken device): process() stops after two rings' worth instead of looping for ever.
    TongaRig rig;
    CHECK(rig.ready);
    rig.gpu.ih_overflow_stuck = true;
    AmdPolarisIhSources sources;
    device_set_wptr(rig.c(), 0x100 | 1);
    rig.gpu.poke(reg::kIhRbWptr, 0x100 | 1);
    CHECK_EQ(rig.ih.process(sources), 2 * 4096);
    CHECK(rig.ih.pending());
    CHECK(rig.ih.overflows() >= 2);
  }
  {
    // The shadow says overflow but the register has already cleared it: its value is used as it is, nothing dropped.
    TongaRig rig;
    CHECK(rig.ready);
    Recorder all;
    AmdPolarisIhSources sources;
    CHECK(sources.add(reg::kSrcCpEndOfPipe, &all.handler));
    for (uint32_t offset = 0; offset < 64; offset += 16) device_write_entry(rig.c(), offset, reg::kSrcCpEndOfPipe, offset, 0, 0, 0);
    device_set_wptr(rig.c(), 32 | 1);
    rig.gpu.poke(reg::kIhRbWptr, 48);
    rig.gpu.clear_log();
    CHECK_EQ(rig.ih.process(sources), 3);
    CHECK_EQ(rig.ih.overflows(), 0);
    CHECK(rig.gpu.writes_to(reg::kIhRbCntl).empty());
    CHECK_EQ(rig.ih.read_pointer(), 48);
  }
}

void test_decoders() {
  const CpRingId cp = decode_cp_ring_id((5u << 4) | (2u << 2) | 3u);
  CHECK(cp.me == 2 && cp.pipe == 3 && cp.queue == 5);
  const CpRingId gfx = decode_cp_ring_id(0);
  CHECK(gfx.me == 0 && gfx.pipe == 0 && gfx.queue == 0);
  const SdmaRingId sdma = decode_sdma_ring_id((2u << 2) | 1u);
  CHECK(sdma.engine == 1 && sdma.queue == 2);

  const SqInterrupt a = decode_sq_interrupt((0u << 26) | (3u << 24) | 0xA5);
  CHECK(a.encoding == SqEncoding::Auto && a.se == 3 && a.conditions == 0xA5 && a.cu == 0);
  const uint32_t wave = (1u << 26) | (2u << 24) | (0xBu << 20) | (2u << 18) | (9u << 14) | (5u << 10) | (1u << 9) | (1u << 8) | 0x3C;
  const SqInterrupt w = decode_sq_interrupt(wave);
  CHECK(w.encoding == SqEncoding::Wave && w.se == 2 && w.cu == 0xB && w.simd == 2 && w.wave == 9 && w.vmid == 5 && w.privileged &&
        w.sh == 1 && w.data == 0x3C && w.conditions == 0);
  const SqInterrupt e = decode_sq_interrupt((2u << 26) | (1u << 24) | (4u << 20));
  CHECK(e.encoding == SqEncoding::Error && e.se == 1 && e.cu == 4 && !e.privileged);
  CHECK(decode_sq_interrupt(3u << 26).encoding == SqEncoding::Reserved);

  drivertest::FakeDriverTime time;
  FakeAmdPolarisGpu gpu;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Fiji));
  gpu.poke(reg::kSqEdcInfo, 3u << 6);
  CHECK(read_sq_edc_source(access, 2, 1, 7) == SqEdcSource::Vgpr);
  const std::vector<uint32_t> index = gpu.writes_to(reg::kGrbmGfxIndex);
  CHECK(index.size() == 2 && index[0] == ((2u << 16) | (1u << 8) | 7u) && index[1] == 0xE0000000u);
  gpu.poke(reg::kSqEdcInfo, 7u << 6);
  CHECK(read_sq_edc_source(access, 0, 0, 0) == SqEdcSource::Unknown);
  CHECK(strcmp(sq_edc_source_name(SqEdcSource::Lds), "LDS") == 0);
  CHECK(strcmp(ih_source_name(181), "CP end of pipe") == 0);
  CHECK(strcmp(ih_source_name(239), "SQ interrupt message") == 0);
  CHECK(ih_source_name(1) == nullptr);
}

void test_device_thread() {
  TongaRig rig;
  CHECK(rig.ready);
  rig.ih.enable();
  std::atomic<uint32_t> received{0};
  std::atomic<uint32_t> last{0};
  std::atomic<bool> in_order{true};
  struct Counter {
    std::atomic<uint32_t>* received;
    std::atomic<uint32_t>* last;
    std::atomic<bool>* in_order;
    static void on_entry(void* context, const IhEntry& entry) {
      Counter* self = static_cast<Counter*>(context);
      if (entry.data != self->last->load() + 1) self->in_order->store(false);
      self->last->store(entry.data);
      self->received->fetch_add(1);
    }
  } counter{&received, &last, &in_order};
  IhHandler handler{&Counter::on_entry, &counter};
  AmdPolarisIhSources sources;
  CHECK(sources.add(reg::kSrcSdmaTrap, &handler));
  constexpr uint32_t kTotal = 20000;
  std::thread device([&rig] {
    uint32_t wptr = 0;
    for (uint32_t n = 1; n <= kTotal; ++n) {
      // Never overrun the driver: leave one slot free.
      while (((wptr + 16) & 0xFFFF) == rig.ih.read_pointer()) std::this_thread::yield();
      device_write_entry(rig.c(), wptr, reg::kSrcSdmaTrap, n, 0, 0, 0);
      wptr = (wptr + 16) & 0xFFFF;
      device_set_wptr(rig.c(), wptr);
    }
  });
  std::thread driver([&rig, &sources, &received] {
    while (received.load() < kTotal) {
      if (rig.ih.pending()) (void)rig.ih.process(sources);
      else std::this_thread::yield();
    }
  });
  device.join();
  driver.join();
  CHECK_EQ(received.load(), kTotal);
  CHECK(in_order.load());
  CHECK_EQ(rig.ih.overflows(), 0);
}

}  // namespace

int main() {
  test_entry_decode();
  test_program_tonga();
  test_program_carrizo(Chip::Carrizo);
  test_program_carrizo(Chip::Stoney);
  test_program_carrizo(Chip::Topaz);
  test_handling();
  test_reread_and_overflow();
  test_decoders();
  test_device_thread();
  if (g_failed) {
    printf("AmdPolarisIhTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisIhTest: all passed\n");
  return 0;
}
