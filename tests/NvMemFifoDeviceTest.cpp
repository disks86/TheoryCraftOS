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

// The unit against device models written from docs/Hardware/Nvidia/MemoryAndFifo.md (checklist item 14 of section 18): on the GK104
// model (tests/FakeNvMemFifoGk104.hpp) PFIFO init with PTOP, the BAR1 binding, channels with RAMFC/USERD in VRAM, runlists, NOP
// pushbuffers through the GPFIFO ring, a semaphore release, fence round trips within and across channels (with ACQUIRE_SWITCH), a
// software method through the PBDMA interrupt, a deliberately faulting access reported with the right instance and address and then
// recovered with the unit's recovery sequence, a fatal PBDMA error, runlist add/remove under load, a wrap of the GPFIFO ring, the TLB
// invalidate, a dead GPU; on the NV25 model (tests/FakeNvMemFifoNv17.hpp) PFIFO init, the DMA pushbuffer ring with its skip area and its
// wrap through the JUMP, CALL/RETURN, an invalid command recovered by the DMA_PUSHER handler, and a fetcher that lags behind.
#include <memory>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "FakeNvMemFifoGk104.hpp"
#include "FakeNvMemFifoMemory.hpp"
#include "FakeNvMemFifoNv17.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFence.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRecovery.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using hardware::driver::RegisterWindow;
using nvmftest::FakeNvMemFifoGk104;
using nvmftest::FakeNvMemFifoNv17;
using nvmftest::HostAllocator;
using W = NvMemFifoWait;
using A = NvMemFifoAperture;

namespace {

// The CPU's view of GPU memory as 32-bit words. The models' memory is a byte vector whose regions start 4 KiB aligned (the vector's data
// is at least 16-byte aligned), and it outlives every view made here, so the cast is aligned and its lifetime is the model's.
ArrayView<uint32_t> words(ByteView bytes) { return ArrayView<uint32_t>(reinterpret_cast<uint32_t*>(bytes.data()), bytes.size() / 4); }

bool no_violations(const std::vector<std::string>& v) {
  for (const std::string& s : v) printf("  model: %s\n", s.c_str());
  return v.empty();
}

// ---------------------------------------------------------------- GK104 ----------------------------------------------------------------

struct Events final : INvMemFifoPfifoEvents {
  std::vector<NvMemFifoMmuFault> faults;
  std::vector<uint32_t> rebinds;
  struct Sw {
    uint32_t pbdma, channel, subchannel, method, data;
  };
  std::vector<Sw> software;
  struct Err {
    uint32_t pbdma, channel, intr0;
    bool fatal;
  };
  std::vector<Err> errors;
  uint32_t ctxsw = 0, non_stalls = 0;
  void mmu_fault(const NvMemFifoMmuFault& f) override { faults.push_back(f); }
  void rebind_bar(uint32_t bar) override { rebinds.push_back(bar); }
  bool software_method(uint32_t pbdma, uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) override {
    software.push_back({pbdma, channel, subchannel, method, data});
    return true;
  }
  void pbdma_error(uint32_t pbdma, uint32_t channel, uint32_t intr0, uint32_t, bool fatal) override {
    errors.push_back({pbdma, channel, intr0, fatal});
  }
  void ctxsw_timeout() override { ++ctxsw; }
  void non_stall() override { ++non_stalls; }
};

struct Gk104 {
  static constexpr uint64_t kUserdBar1 = 0x100000, kFenceBar1 = 0x200000, kFenceVa = 0x10000000, kChannelVa = 0x20000000;
  static constexpr uint32_t kPushWords = 0x4000, kChunkWords = 0x100;

  struct Channel {
    uint32_t id = 0;
    uint32_t runlist = 0;
    FakeNvMemFifoGk104::Region inst, ring, push;
    uint64_t ring_va = 0, push_va = 0;
    std::unique_ptr<NvMemFifoGpfifoRing> gp;
    std::unique_ptr<RegisterWindow> userd;
    uint32_t chunk = 0;
    NvMemFifoChannelRef ref;
    NvMemFifoFenceChannel fence;
  };

  FakeDriverTime time;
  FakeNvMemFifoGk104 gpu{&time};
  NvMemFifoChip chip = nvmftest::chip(0xe4);
  HostAllocator host;
  NvMemFifoAddressSpace bar1{host, gpu.tables()};
  NvMemFifoAddressSpace vm{host, gpu.tables()};
  FakeNvMemFifoGk104::Region bar1_block, userd, fences;
  std::unique_ptr<RegisterWindow> fence_window;
  std::unique_ptr<NvMemFifoRunlist> runlists[2];
  std::vector<std::unique_ptr<Channel>> channels;
  NvMemFifoPbdmas pbdmas;
  NvMemFifoTopology topology;

  bool map(NvMemFifoAddressSpace& space, uint64_t va, uint64_t physical, uint64_t bytes) {
    NvMemFifoMapRequest m;
    m.va = va;
    m.bytes = (bytes + 0xfff) & ~0xfffull;
    m.aperture = A::Vram;
    m.physical = physical;
    m.page_shift = 12;
    return space.map(m) == NvMemFifoMapResult::Done;
  }

  bool setup() {
    gpu.poke(0x000000, 0x0e4000a1);   // PMC_BOOT_0 (anything but all-ones)
    bool ok = nvmf_gk104_fifo_init(chip, gpu, kUserdBar1, &pbdmas, &topology) == W::Ok;
    NvMemFifoSpaceConfig bar_config;
    bar_config.bytes = 16ull << 20;
    ok = ok && bar1.initialize(chip, bar_config);
    bar1_block = gpu.vram_alloc(4096);
    NvMemFifoGf100Bar b;
    b.bar = 1;
    b.block = bar1_block.view;
    b.block_address = bar1_block.address;
    b.space = bar1.pdb().value();
    b.bar_bytes = 16ull << 20;
    ok = ok && nvmf_gf100_bar_bind(chip, gpu, time, b) == W::Ok;
    userd = gpu.vram_alloc(FakeNvMemFifoGk104::kChannels * 0x200);
    fences = gpu.vram_alloc(4096);
    ok = ok && map(bar1, kUserdBar1, userd.address, userd.view.size()) && map(bar1, kFenceBar1, fences.address, 4096);
    NvMemFifoSpaceConfig vm_config;
    vm_config.bytes = 1ull << 32;
    ok = ok && vm.initialize(chip, vm_config) && map(vm, kFenceVa, fences.address, 4096);
    fence_window = std::make_unique<RegisterWindow>(gpu.bar1(), kFenceBar1, 4096);
    for (uint32_t r = 0; r < 2; ++r) {
      const FakeNvMemFifoGk104::Region a = gpu.vram_alloc(4096), c = gpu.vram_alloc(4096);
      runlists[r] = std::make_unique<NvMemFifoRunlist>(chip, NvMemFifoRunlist::Buffer{a.view, a.address, A::Vram},
                                                       NvMemFifoRunlist::Buffer{c.view, c.address, A::Vram}, r);
    }
    return ok;
  }

  Channel* create(uint32_t id, uint32_t runlist, uint32_t entries = 64) {
    auto ch = std::make_unique<Channel>();
    ch->id = id;
    ch->runlist = runlist;
    ch->inst = gpu.vram_alloc(4096);
    ch->ring = gpu.vram_alloc(entries * 8ull);
    ch->push = gpu.vram_alloc(kPushWords * 4ull);
    ch->push_va = kChannelVa + 0x100000ull * id;
    ch->ring_va = ch->push_va + 0x80000;
    bool ok = map(vm, ch->push_va, ch->push.address, ch->push.view.size()) && map(vm, ch->ring_va, ch->ring.address, ch->ring.view.size());
    ok = ok && nvmf_bind_instance_pdb(chip, ch->inst.view, vm.pdb().value());
    NvMemFifoRamfc ramfc;
    ramfc.gpfifo.address = ch->ring_va;
    ramfc.gpfifo.entries = entries;
    ramfc.userd = userd.address + 0x200ull * id;
    ramfc.channel = id;
    ok = ok && nvmf_ramfc(chip, ch->inst.view, ramfc);
    const Optional<NvMemFifoUserdLocation> where = nvmf_userd_location(chip, id, kUserdBar1);
    ok = ok && where.has_value() && where->offset == kUserdBar1 + 0x200ull * id;
    ok = ok && nvmf_userd_clear(userd.view.subview(0x200ull * id, 0x200));
    ch->userd = std::make_unique<RegisterWindow>(gpu.bar1(), kUserdBar1 + 0x200ull * id, 0x200);
    ch->gp = std::make_unique<NvMemFifoGpfifoRing>(chip, words(ch->ring.view), entries);
    ok = ok && ch->gp->init();
    ch->ref.id = id;
    ch->ref.instance = ch->inst.address;
    ch->ref.runlist = runlist;
    ok = ok && nvmf_channel_bind(chip, gpu, ch->ref) == W::Ok && nvmf_channel_enable(chip, gpu, ch->ref) == W::Ok;
    ch->fence.slot_va = kFenceVa + 16ull * id;
    CHECK(ok);
    if (!ok) return nullptr;
    channels.push_back(std::move(ch));
    return channels.back().get();
  }

  NvMemFifoWait commit(uint32_t runlist, std::initializer_list<uint32_t> ids) {
    std::vector<NvMemFifoRunlistItem> items;
    for (uint32_t id : ids) {
      NvMemFifoRunlistItem it;
      it.id = id;
      items.push_back(it);
    }
    return runlists[runlist]->commit(gpu, time, ArrayView<const NvMemFifoRunlistItem>(items.data(), items.size()));
  }

  // Writes one pushbuffer chunk with `fill`, puts it on the GPFIFO ring and kicks.
  template <typename F>
  bool submit(Channel& ch, F fill) {
    const uint32_t chunk = ch.chunk++ % (kPushWords / kChunkWords);
    NvMemFifoPushWriter w(chip, words(ch.push.view).subview(chunk * kChunkWords, kChunkWords));
    if (!fill(w) || w.failed() || w.size() == 0) return false;
    if (ch.gp->reserve(*ch.userd, time, 1) != W::Ok) return false;
    NvMemFifoGpEntry e;
    e.address = ch.push_va + chunk * kChunkWords * 4ull;
    e.length_words = static_cast<uint32_t>(w.size());
    if (ch.gp->push(e) != NvMemFifoGpError::None) return false;
    return ch.gp->kick(*ch.userd, nullptr, {}) == W::Ok;
  }
  bool fence(Channel& ch, uint32_t sequence) {
    return submit(ch, [&](NvMemFifoPushWriter& w) { return nvmf_fence_emit(chip, w, ch.fence, sequence) == NvMemFifoFenceResult::Ok; });
  }
  Optional<uint32_t> fence_value(const Channel& ch) {
    NvMemFifoFenceReader r = NvMemFifoFenceReader::slot(*fence_window, 16ull * ch.id);
    r.set_presence_check(&gpu);
    return r.current();
  }
  bool fence_is(const Channel& ch, uint32_t v) {
    const Optional<uint32_t> f = fence_value(ch);
    return f.has_value() && *f == v;
  }
  uint32_t gp_get(const Channel& ch) { return ch.userd->read32(kNvmfUserdGpGet); }
};

void gk104_init() {
  Gk104 g;
  CHECK(g.setup());
  CHECK(g.pbdmas.mask == 3 && g.pbdmas.count == 2 && g.pbdmas.runlists[0] == 1 && g.pbdmas.runlists[1] == 2);
  const NvMemFifoEngine* gr = nvmf_ptop_find(g.topology, kNvmfEngineGr, 0);
  const NvMemFifoEngine* ce = nvmf_ptop_find(g.topology, kNvmfEngineCe0, 0);
  CHECK(g.topology.count == 2 && gr && ce);
  if (gr && ce) {
    CHECK(gr->runlist == 0 && gr->fault_id == FakeNvMemFifoGk104::kGrFaultId && gr->engine_id == 0 && gr->reset == 12);
    CHECK(ce->runlist == 1 && ce->fault_id == FakeNvMemFifoGk104::kCe0FaultId && ce->engine_id == 1 && ce->reset == 6);
  }
  CHECK(g.gpu.peek(0x002254) == (0x10000000u | (Gk104::kUserdBar1 >> 12)));
  CHECK(g.gpu.peek(0x001704) == (0x80000000u | (g.bar1_block.address >> 12)));
  // The USERD array is reachable through BAR1: a CPU write lands in VRAM where the PBDMA reads it.
  RegisterWindow u(g.gpu.bar1(), Gk104::kUserdBar1 + 0x200 * 3, 0x200);
  u.write32(0x48, 0x1234abcd);
  CHECK(g.gpu.vram32(g.userd.address + 0x200 * 3 + 0x48) == 0x1234abcd);
  CHECK(no_violations(g.gpu.model_violations()));
}

void gk104_nop_pushbuffers() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* ch = g.create(1, 0);
  if (!ch) return;
  CHECK(g.commit(0, {1}) == W::Ok);
  uint64_t last_end = 0;
  for (uint32_t i = 0; i < 5; ++i) {
    const uint32_t chunk = ch->chunk % (Gk104::kPushWords / Gk104::kChunkWords);
    CHECK(g.submit(*ch, [&](NvMemFifoPushWriter& w) {
      for (uint32_t n = 0; n < 16 + i; ++n)
        if (!w.nop()) return false;
      last_end = ch->push_va + chunk * Gk104::kChunkWords * 4ull + w.size() * 4;
      return true;
    }));
  }
  CHECK(g.gp_get(*ch) == 5 && ch->gp->update_get(*ch->userd) && ch->gp->free() == 64 - 1);
  const Optional<uint64_t> top = nvmf_top_level_get(*ch->userd);
  CHECK(top.has_value() && *top == last_end);
  // END_PB_SEGMENT stops the segment: the words after it are not decoded (here a method the class does not have would be an error).
  CHECK(g.submit(*ch, [&](NvMemFifoPushWriter& w) { return w.nop() && w.end_segment() && w.legacy_increasing(0, 0x00fc, {}); }));
  CHECK(g.gp_get(*ch) == 6 && !g.gpu.halted(1) && g.gpu.engine_methods(0).empty());
  // A NOP control entry (LENGTH 0) is skipped.
  CHECK(ch->gp->reserve(*ch->userd, g.time, 1) == W::Ok);
  NvMemFifoGpEntry nop;
  CHECK(ch->gp->push(nop) == NvMemFifoGpError::None && ch->gp->kick(*ch->userd, nullptr, {}) == W::Ok);
  CHECK(g.gp_get(*ch) == 7);
  CHECK(no_violations(g.gpu.model_violations()));
}

void gk104_semaphore_and_fences() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* a = g.create(1, 0);
  Gk104::Channel* b = g.create(2, 0);
  if (!a || !b) return;
  CHECK(g.commit(0, {2, 1}) == W::Ok);   // b first: its wait below must let a run (ACQUIRE_SWITCH)

  // A plain 4-byte semaphore release.
  uint32_t release = 0;
  CHECK(nvmf_semaphored_value(g.chip, NvMemFifoSemaphoreOp::Release, false, true, true, &release));
  CHECK(g.submit(*a, [&](NvMemFifoPushWriter& w) { return w.semaphore(0, Gk104::kFenceVa + 0x800, 0xcafe0001u, release); }));
  CHECK(g.gpu.vram32(g.fences.address + 0x800) == 0xcafe0001u && g.gpu.vram32(g.fences.address + 0x804) == 0);

  // Fence round trip on one channel: the long release writes the sequence and the PTIMER time; NON_STALL_INTERRUPT follows.
  CHECK(nvmf_fifo_nonstall_enable(g.chip, g.gpu, true) == W::Ok);
  g.time.advance(1234);
  CHECK(g.fence(*a, 1) && g.fence_is(*a, 1));
  NvMemFifoFenceReader reader = NvMemFifoFenceReader::slot(*g.fence_window, 16 * a->id);
  CHECK(reader.wait(g.time, 1, 1000) == W::Ok);
  const Optional<uint64_t> ts = reader.timestamp();
  CHECK(ts.has_value() && *ts == g.time.now_us() * 1000);
  CHECK(g.gpu.non_stall_count() == 1);
  Events ev;
  NvMemFifoGf100Report rep;
  CHECK(nvmf_gf100_pfifo_intr(g.chip, g.gpu, ev, &rep) && rep.non_stall && ev.non_stalls == 1);
  CHECK((g.gpu.peek(0x002100) & 0x80000000u) == 0);

  // Across channels: b waits for a's fence 2, then signals 7. Until a reaches 2, b's fence stays.
  CHECK(g.submit(*b, [&](NvMemFifoPushWriter& w) {
    return nvmf_fence_sync(g.chip, w, b->fence, a->fence.slot_va, 2) == NvMemFifoFenceResult::Ok &&
           nvmf_fence_emit(g.chip, w, b->fence, 7) == NvMemFifoFenceResult::Ok;
  }));
  CHECK(g.fence_is(*b, 0) && g.gp_get(*b) == 0);
  CHECK(reader.wait(g.time, 2, 500) == W::Timeout);
  CHECK(g.fence(*a, 2));
  CHECK(g.fence_is(*a, 2) && g.fence_is(*b, 7) && g.gp_get(*b) == 1);

  // The model's side of ACQUIRE_SWITCH: an acquire without it holds the PBDMA, so a cannot run until the CPU releases the word.
  uint32_t acquire = 0;
  CHECK(nvmf_semaphored_value(g.chip, NvMemFifoSemaphoreOp::AcquireGeq, false, false, false, &acquire));
  CHECK(g.submit(*b, [&](NvMemFifoPushWriter& w) { return w.semaphore(0, Gk104::kFenceVa + 0x900, 5, acquire); }));
  CHECK(g.fence(*a, 3));
  CHECK(g.fence_is(*a, 2));
  g.gpu.set_vram32(g.fences.address + 0x900, 5);
  g.gpu.run();
  CHECK(g.fence_is(*a, 3) && g.gp_get(*b) == 2);
  CHECK(no_violations(g.gpu.model_violations()));
}

void gk104_software_method() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* ch = g.create(1, 0);
  if (!ch) return;
  CHECK(g.commit(0, {1}) == W::Ok);
  CHECK(g.submit(*ch, [&](NvMemFifoPushWriter& w) {
    return w.set_object(5, (0x1fu << 16) | 0x506e) && w.method(5, 0x0150, 42) &&
           nvmf_fence_emit(g.chip, w, ch->fence, 9) == NvMemFifoFenceResult::Ok;
  }));
  CHECK(g.gpu.software_interrupts() == 1 && g.fence_is(*ch, 0));   // stopped at the software method
  Events ev;
  NvMemFifoGf100Report rep;
  CHECK(nvmf_gf100_pfifo_intr(g.chip, g.gpu, ev, &rep));
  CHECK(ev.software.size() == 1 && rep.software_methods == 1 && ev.errors.empty());
  if (!ev.software.empty()) {
    const Events::Sw& s = ev.software[0];
    CHECK(s.pbdma == 0 && s.channel == 1 && s.subchannel == 5 && s.method == 0x0150 && s.data == 42);
  }
  // The handler put the NOP into METHOD0 and acknowledged: the PBDMA went on without raising the method again.
  CHECK(g.gpu.software_interrupts() == 1 && g.fence_is(*ch, 9) && !g.gpu.halted(1));
  CHECK(no_violations(g.gpu.model_violations()));
}

struct Recovery final : INvMemFifoRecoveryHooks {
  Gk104* g = nullptr;
  uint32_t runlist = 0;
  std::vector<uint32_t> keep;
  std::vector<uint32_t> resets;
  bool reset_engine(uint32_t engine) override {
    resets.push_back(engine);
    g->gpu.reset_engine(engine);
    return true;
  }
  NvMemFifoWait commit_runlist() override {
    std::vector<NvMemFifoRunlistItem> items;
    for (uint32_t id : keep) {
      NvMemFifoRunlistItem it;
      it.id = id;
      items.push_back(it);
    }
    return g->runlists[runlist]->commit(g->gpu, g->time, ArrayView<const NvMemFifoRunlistItem>(items.data(), items.size()));
  }
};

// The recovery writes of 14.6 in order: block runlist 0, ENABLE_CLR of channel 1 (a read-modify-write of the control word: only bit 11 of
// the write-to-set bits), the fault clear of runlist 0, unblock.
bool recovery_order(const FakeNvMemFifoGk104& gpu) {
  const std::vector<drivertest::RegisterModel::Write> all = gpu.writes();
  uint32_t step = 0;
  for (const drivertest::RegisterModel::Write& w : all) {
    if (step == 0 && w.offset == 0x002630 && w.value == 1) step = 1;
    else if (step == 1 && w.offset == 0x800004 + 8 && (w.value & 0xc00) == 0x800) step = 2;
    else if (step == 2 && w.offset == 0x00262c && w.value == 1) step = 3;
    else if (step == 3 && w.offset == 0x002630 && w.value == 0) step = 4;
  }
  return step == 4;
}

void gk104_fault_and_recovery() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* a = g.create(1, 0);
  Gk104::Channel* b = g.create(2, 0);
  if (!a || !b) return;
  CHECK(g.commit(0, {1, 2}) == W::Ok);

  // a uses GR, so GR holds its context.
  CHECK(g.submit(*a, [&](NvMemFifoPushWriter& w) {
    const uint32_t data[2] = {1, 2};
    return w.set_object(0, 0xa097) && w.increasing(0, 0x0200, ArrayView<const uint32_t>(data));
  }));
  const std::vector<FakeNvMemFifoGk104::EngineMethod> gr = g.gpu.engine_methods(0);
  CHECK(gr.size() == 2 && gr[0].channel == 1 && gr[0].method == 0x0200 && gr[1].method == 0x0204 && gr[1].data == 2);

  // A page a releases to, used once (the TLB now holds it), then unmapped.
  constexpr uint64_t kVa = 0x30000000;
  const FakeNvMemFifoGk104::Region page = g.gpu.vram_alloc(4096);
  CHECK(g.map(g.vm, kVa, page.address, 4096));
  uint32_t release = 0;
  CHECK(nvmf_semaphored_value(g.chip, NvMemFifoSemaphoreOp::Release, false, true, true, &release));
  auto store = [&](uint32_t v) { return g.submit(*a, [&](NvMemFifoPushWriter& w) { return w.semaphore(0, kVa + 0x40, v, release); }); };
  CHECK(store(1) && g.gpu.vram32(page.address + 0x40) == 1);
  CHECK(g.vm.unmap(kVa, 4096) == NvMemFifoMapResult::Done);
  // Without an invalidate the stale TLB entry still translates.
  CHECK(store(2) && g.gpu.vram32(page.address + 0x40) == 2 && !g.gpu.halted(1));
  const uint32_t before = g.gpu.invalidates();
  NvMemFifoInvalidate inv;
  CHECK(nvmf_tlb_invalidate(g.chip, g.gpu, g.time, A::Vram, g.vm.pdb().value().address, inv) == W::Ok);
  CHECK(g.gpu.invalidates() == before + 1);
  // Now the access faults: a stops, its PBDMA and runlist with it, so b's work waits.
  CHECK(store(3) && g.gpu.vram32(page.address + 0x40) == 2 && g.gpu.halted(1));
  CHECK(g.fence(*b, 5) && g.fence_is(*b, 0));

  Events ev;
  NvMemFifoGf100Report rep;
  CHECK(nvmf_gf100_pfifo_intr(g.chip, g.gpu, ev, &rep));
  CHECK(ev.faults.size() == 1 && rep.fault_units == (1u << FakeNvMemFifoGk104::kHostFaultUnit0) && ev.rebinds.empty());
  if (!ev.faults.empty()) {
    const NvMemFifoMmuFault& f = ev.faults[0];
    CHECK(f.instance == a->inst.address && f.address == kVa + 0x40 && f.engine == FakeNvMemFifoGk104::kHostFaultUnit0);
    CHECK(f.reason == FakeNvMemFifoGk104::kPte && f.hub && f.client == FakeNvMemFifoGk104::kHubHost && f.write());
  }
  CHECK(g.gpu.peek(0x00259c) == 0);

  // Recovery of runlist 0 with a killed: the unit blocks, disables a, waits for PBDMA 0, resets GR (which holds a), commits b alone,
  // clears the fault and unblocks.
  Recovery hooks;
  hooks.g = &g;
  hooks.keep = {2};
  const uint32_t engines[1] = {0};
  NvMemFifoRecoveryTarget t;
  t.runlist = 0;
  t.pbdma_mask = 1;
  t.engines = ArrayView<const uint32_t>(engines);
  const NvMemFifoChannelRef killed[1] = {a->ref};
  NvMemFifoRecoveryReport report;
  CHECK(nvmf_recover_runlist(g.chip, g.gpu, g.time, t, ArrayView<const NvMemFifoChannelRef>(killed), {}, hooks, &report) == W::Ok);
  CHECK(report.result == W::Ok && !report.pbdmas_timed_out && report.engines_reset == 1 && hooks.resets.size() == 1);
  CHECK(g.gpu.engine_resets(0) == 1 && g.gpu.peek(0x002630) == 0);
  CHECK(recovery_order(g.gpu));
  // b goes on; a stays dead and is unbound.
  CHECK(g.fence_is(*b, 5));
  CHECK(g.fence(*b, 6) && g.fence_is(*b, 6));
  CHECK(nvmf_channel_unbind(g.chip, g.gpu, a->ref) == W::Ok && (g.gpu.peek(0x002100) & 1) == 0);
  CHECK(no_violations(g.gpu.model_violations()));
}

void gk104_fault_recovery_failures() {
  // A PBDMA that never lets go of the dead channel: recovery reports the timeout and goes on (the engine reset is what clears a hang).
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* a = g.create(1, 0);
  if (!a) return;
  CHECK(g.commit(0, {1}) == W::Ok);
  uint32_t release = 0;
  CHECK(nvmf_semaphored_value(g.chip, NvMemFifoSemaphoreOp::Release, false, true, true, &release));
  CHECK(g.submit(*a, [&](NvMemFifoPushWriter& w) { return w.semaphore(0, 0x7000000, 1, release); }));   // never mapped
  CHECK(g.gpu.halted(1));
  Events ev;
  NvMemFifoGf100Report rep;
  CHECK(nvmf_gf100_pfifo_intr(g.chip, g.gpu, ev, &rep) && ev.faults.size() == 1);
  if (!ev.faults.empty()) CHECK(ev.faults[0].reason == FakeNvMemFifoGk104::kPde && ev.faults[0].address == 0x7000000 && ev.faults[0].instance == a->inst.address);
  g.gpu.pbdma_hang = true;
  Recovery hooks;
  hooks.g = &g;
  const uint32_t engines[1] = {0};
  NvMemFifoRecoveryTarget t;
  t.pbdma_mask = 1;
  t.engines = ArrayView<const uint32_t>(engines);
  const NvMemFifoChannelRef killed[1] = {a->ref};
  NvMemFifoRecoveryReport report;
  const uint64_t start = g.time.now_us();
  (void)nvmf_recover_runlist(g.chip, g.gpu, g.time, t, ArrayView<const NvMemFifoChannelRef>(killed), {}, hooks, &report);
  CHECK(report.pbdmas_timed_out && g.time.now_us() - start >= 2000000);
  CHECK(g.gpu.peek(0x002630) == 0);   // unblocked even so
  // A runlist update that never finishes and a preempt that never finishes time out.
  g.gpu.runlist_stuck = true;
  CHECK(g.commit(0, {}) == W::Timeout);
  g.gpu.runlist_stuck = false;
  g.gpu.preempt_stuck = true;
  CHECK(nvmf_channel_preempt(g.chip, g.gpu, g.time, a->ref, false, 0) == W::Timeout);
}

void gk104_fatal_pbdma_error() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* a = g.create(1, 0);
  Gk104::Channel* b = g.create(2, 0);
  if (!a || !b) return;
  CHECK(g.commit(0, {1, 2}) == W::Ok);
  // SEC_OP 6 is reserved: PBENTRY, one of the bits that kill the channel.
  CHECK(g.submit(*a, [&](NvMemFifoPushWriter& w) { return w.nop() && w.rewind(0) && w.nop(); }));
  const uint32_t chunk = a->chunk % (Gk104::kPushWords / Gk104::kChunkWords);
  words(a->push.view)[chunk * Gk104::kChunkWords] = 0xc0000000u;
  CHECK(a->gp->reserve(*a->userd, g.time, 1) == W::Ok);
  NvMemFifoGpEntry e;
  e.address = a->push_va + chunk * Gk104::kChunkWords * 4ull;
  e.length_words = 1;
  CHECK(a->gp->push(e) == NvMemFifoGpError::None && a->gp->kick(*a->userd, nullptr, {}) == W::Ok);
  CHECK(g.gpu.halted(1));
  Events ev;
  NvMemFifoGf100Report rep;
  CHECK(nvmf_gf100_pfifo_intr(g.chip, g.gpu, ev, &rep));
  CHECK(ev.errors.size() == 1 && rep.fatal_pbdmas == 1);
  if (!ev.errors.empty()) CHECK(ev.errors[0].fatal && ev.errors[0].channel == 1 && (ev.errors[0].intr0 & FakeNvMemFifoGk104::kIntrPbentry));
  CHECK(g.gpu.peek(0x040000 + 0x108) == 0 && g.gpu.peek(0x040000 + 0x0c0) == kNvmfPbdmaMethod0Nop);
  // Acknowledged, but the channel stays dead: b waits behind it until a is recovered.
  CHECK(g.fence(*b, 3) && g.fence_is(*b, 0));
  Recovery hooks;
  hooks.g = &g;
  hooks.keep = {2};
  const uint32_t engines[1] = {0};
  NvMemFifoRecoveryTarget t;
  t.pbdma_mask = 1;
  t.engines = ArrayView<const uint32_t>(engines);
  const NvMemFifoChannelRef killed[1] = {a->ref};
  NvMemFifoRecoveryReport report;
  CHECK(nvmf_recover_runlist(g.chip, g.gpu, g.time, t, ArrayView<const NvMemFifoChannelRef>(killed), {}, hooks, &report) == W::Ok);
  CHECK(report.engines_reset == 0 && g.fence_is(*b, 3));   // GR never held a: nothing reset
  CHECK(no_violations(g.gpu.model_violations()));
}

void gk104_runlist_add_remove() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* ch[4] = {g.create(1, 0), g.create(2, 0), g.create(3, 0), g.create(4, 1)};
  for (Gk104::Channel* c : ch)
    if (!c) return;
  CHECK(g.commit(0, {1, 2, 3}) == W::Ok && g.commit(1, {4}) == W::Ok);
  g.gpu.auto_run = false;
  for (uint32_t i = 0; i < 4; ++i) CHECK(g.fence(*ch[i], 10 + i));
  // Channel 3 leaves: preempt, disable, commit without it, all while work is queued.
  CHECK(nvmf_channel_preempt(g.chip, g.gpu, g.time, ch[2]->ref, false, 0) == W::Ok);
  CHECK(nvmf_channel_disable(g.chip, g.gpu, ch[2]->ref) == W::Ok);
  CHECK(g.commit(0, {1, 2}) == W::Ok);
  g.gpu.run();
  CHECK(g.fence_is(*ch[0], 10) && g.fence_is(*ch[1], 11) && g.fence_is(*ch[2], 0) && g.fence_is(*ch[3], 13));
  CHECK(g.gp_get(*ch[2]) == 0);
  // Back on: its queued work runs.
  CHECK(nvmf_channel_enable(g.chip, g.gpu, ch[2]->ref) == W::Ok && g.commit(0, {1, 2, 3}) == W::Ok);
  g.gpu.run();
  CHECK(g.fence_is(*ch[2], 12));
  // Under load: 200 steps of submissions and random membership changes; a channel on the list always catches up with what it was given.
  uint32_t seq[3] = {10, 11, 12};
  bool member[3] = {true, true, true};
  uint32_t state = 12345;
  for (uint32_t step = 0; step < 200; ++step) {
    state = state * 1103515245u + 12345u;
    const uint32_t c = (state >> 16) % 3;
    if ((state >> 8) & 1) {
      CHECK(g.fence(*ch[c], ++seq[c]));
    } else {
      member[c] = !member[c];
      if (!member[c]) {
        CHECK(nvmf_channel_preempt(g.chip, g.gpu, g.time, ch[c]->ref, false, 0) == W::Ok);
        CHECK(nvmf_channel_disable(g.chip, g.gpu, ch[c]->ref) == W::Ok);
      } else {
        CHECK(nvmf_channel_enable(g.chip, g.gpu, ch[c]->ref) == W::Ok);
      }
      std::vector<NvMemFifoRunlistItem> items;
      for (uint32_t k = 0; k < 3; ++k) {
        if (!member[k]) continue;
        NvMemFifoRunlistItem it;
        it.id = k + 1;
        items.push_back(it);
      }
      CHECK(g.runlists[0]->commit(g.gpu, g.time, ArrayView<const NvMemFifoRunlistItem>(items.data(), items.size())) == W::Ok);
    }
    g.gpu.run();
    for (uint32_t k = 0; k < 3; ++k)
      if (member[k]) CHECK(g.fence_is(*ch[k], seq[k]));
  }
  CHECK(g.gpu.engine_methods(0).empty() && g.fence_is(*ch[3], 13));
  CHECK(no_violations(g.gpu.model_violations()));
}

void gk104_gpfifo_wrap() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* ch = g.create(1, 0, 8);
  if (!ch) return;
  CHECK(g.commit(0, {1}) == W::Ok);
  for (uint32_t n = 1; n <= 50; ++n) {
    CHECK(g.fence(*ch, n) && g.fence_is(*ch, n));
    CHECK(g.gp_get(*ch) == (n & 7) && ch->gp->current() == (n & 7));
  }
  // The fetcher stops: seven entries fill the ring, the eighth waits for GP_GET and times out.
  g.gpu.auto_run = false;
  for (uint32_t n = 51; n < 58; ++n) CHECK(g.fence(*ch, n));
  CHECK(ch->gp->update_get(*ch->userd) && ch->gp->free() == 0);
  CHECK(ch->gp->reserve(*ch->userd, g.time, 1) == W::Timeout);
  // It starts again during the next wait.
  g.time.at(1000, [&] { g.gpu.run(); });
  CHECK(ch->gp->reserve(*ch->userd, g.time, 1) == W::Ok && g.fence_is(*ch, 57));
  CHECK(no_violations(g.gpu.model_violations()));
}

void gk104_dead_gpu() {
  Gk104 g;
  CHECK(g.setup());
  Gk104::Channel* ch = g.create(1, 0);
  if (!ch) return;
  CHECK(g.commit(0, {1}) == W::Ok && g.fence(*ch, 4) && g.fence_is(*ch, 4));
  g.gpu.power_off(true);
  CHECK(!g.fence_value(*ch).has_value());
  NvMemFifoFenceReader r = NvMemFifoFenceReader::slot(*g.fence_window, 16);
  r.set_presence_check(&g.gpu);
  CHECK(r.wait(g.time, 5, 1000) == W::NoDevice);
  Events ev;
  NvMemFifoGf100Report rep;
  (void)nvmf_gf100_pfifo_intr(g.chip, g.gpu, ev, &rep);
  CHECK(rep.device_gone && ev.faults.empty());
  CHECK(g.commit(0, {1}) != W::Ok);
}

// ---------------------------------------------------------------- NV25 -----------------------------------------------------------------

struct Nv25 {
  static constexpr uint32_t kRing = 0x10000, kRingBytes = 0x1000, kCall = 0x20000;
  FakeDriverTime time;
  FakeNvMemFifoNv17 gpu;
  NvMemFifoChip chip = nvmftest::chip(0x25);
  NvMemFifoPraminLayout layout;
  std::unique_ptr<NvMemFifoDmaRing> ring;
  std::unique_ptr<RegisterWindow> userd;

  bool setup(uint32_t channel = 1) {
    bool ok = nvmf_pramin_layout(chip, 0, &layout) && nvmf_nv04_fifo_init(chip, gpu, layout, FakeNvMemFifoNv17::kVramBytes) == W::Ok;
    ok = ok && nvmf_nv04_dma_object(gpu.pramin(layout.objects_offset, 16), kNvmfDmaFromMemory, NvMemFifoDmaTarget::Vram,
                                    NvMemFifoDmaAccess::ReadOnly, 0, FakeNvMemFifoNv17::kVramBytes - 1);
    NvMemFifoDmaChannel dma;
    dma.pushbuf_offset = kRing;
    dma.pushbuf_object = layout.objects_offset;
    ok = ok && nvmf_nv04_ramfc(chip, gpu.pramin(layout.ramfc_offset, layout.ramfc_bytes), channel, dma);
    NvMemFifoChannelRef ref;
    ref.id = channel;
    ok = ok && nvmf_channel_bind(chip, gpu, ref) == W::Ok && nvmf_channel_enable(chip, gpu, ref) == W::Ok;
    ring = std::make_unique<NvMemFifoDmaRing>(chip, words(gpu.vram(kRing, kRingBytes)), kRing);
    userd = std::make_unique<RegisterWindow>(gpu, FakeNvMemFifoNv17::userd(channel), 0x10000);
    return ok && ring->init();
  }
  template <typename F>
  bool submit(uint32_t words_needed, F fill) {
    if (ring->reserve(*userd, time, words_needed) != W::Ok) return false;
    NvMemFifoPushWriter w(chip, ring->space());
    if (!fill(w) || w.failed() || !ring->advance(static_cast<uint32_t>(w.size()))) return false;
    ring->kick(*userd);
    return true;
  }
  uint32_t reference() { return userd->read32(0x48); }
};

void nv25_ring_wrap() {
  Nv25 n;
  CHECK(n.setup());
  CHECK(n.ring->current() == NvMemFifoDmaRing::kSkipWords);
  uint32_t wraps = 0, last = n.ring->current();
  for (uint32_t v = 1; v <= 1500; ++v) {
    CHECK(n.submit(2, [&](NvMemFifoPushWriter& w) { return w.set_reference(0, v); }));
    CHECK(n.reference() == v);
    wraps += n.ring->current() < last;
    last = n.ring->current();
  }
  CHECK(wraps >= 2);   // 3000 words through a ring of 1024
  CHECK(n.gpu.switches() == 1 && no_violations(n.gpu.model_violations()));
  CHECK((n.gpu.peek(0x002100) & (1u << 12)) == 0);
}

void nv25_call_return() {
  Nv25 n;
  CHECK(n.setup());
  // A called buffer that ends with RETURN, entered with CALL from the ring; the ring goes on after it.
  NvMemFifoPushWriter sub(n.chip, words(n.gpu.vram(Nv25::kCall, 0x100)));
  const uint32_t data[2] = {0x11, 0x22};
  CHECK(sub.set_reference(0, 777) && sub.increasing(3, 0x0300, ArrayView<const uint32_t>(data)) && sub.ret());
  CHECK(n.submit(4, [&](NvMemFifoPushWriter& w) { return w.call(Nv25::kCall) && w.set_reference(0, 778); }));
  CHECK(n.reference() == 778);
  const std::vector<FakeNvMemFifoNv17::Method> m = n.gpu.methods();
  CHECK(m.size() == 2 && m[0].method == 0x0300 && m[0].subchannel == 3 && m[1].method == 0x0304 && m[1].data == 0x22 && m[0].channel == 1);
  CHECK(n.gpu.peek(0x00324c) == 0 && no_violations(n.gpu.model_violations()));
}

void nv25_invalid_command() {
  Nv25 n;
  CHECK(n.setup());
  CHECK(n.submit(2, [&](NvMemFifoPushWriter& w) { return w.set_reference(0, 5); }) && n.reference() == 5);
  // Opcode 3 is not a command: DMA_PUSHER with INVALID_CMD, and the pusher stops.
  CHECK(n.ring->reserve(*n.userd, n.time, 3) == W::Ok);
  ArrayView<uint32_t> space = n.ring->space();
  space[0] = 0x60000000u;
  NvMemFifoPushWriter w(n.chip, space.subview(1));
  CHECK(w.set_reference(0, 6));
  CHECK(n.ring->advance(1 + static_cast<uint32_t>(w.size())));
  n.ring->kick(*n.userd);
  CHECK(n.reference() == 5 && (n.gpu.peek(0x002100) & (1u << 12)) && (n.gpu.peek(0x003228) >> 29) == 4);
  NvMemFifoPfifoReport rep;
  CHECK(nvmf_nv04_pfifo_intr(n.chip, n.gpu, nullptr, &rep));
  CHECK(rep.dma_pusher && rep.pusher.error == NvMemFifoDmaPusherError::InvalidCommand && rep.pusher.channel == 1);
  CHECK(rep.pusher.get != rep.pusher.put && n.gpu.peek(0x003244) == n.gpu.peek(0x003240) && n.gpu.peek(0x003228) == 0);
  CHECK((n.gpu.peek(0x002100) & (1u << 12)) == 0);
  // The skipped words are gone (REFERENCE 6 was after the bad word); the next submission runs.
  CHECK(n.submit(2, [&](NvMemFifoPushWriter& w2) { return w2.set_reference(0, 7); }) && n.reference() == 7);
  // RETURN without CALL is RET_SUBR_INACTIVE.
  CHECK(n.submit(1, [&](NvMemFifoPushWriter& w2) { return w2.ret(); }));
  CHECK((n.gpu.peek(0x003228) >> 29) == 3);
  CHECK(nvmf_nv04_pfifo_intr(n.chip, n.gpu, nullptr, &rep) && rep.pusher.error == NvMemFifoDmaPusherError::RetSubrInactive);
  CHECK(n.submit(2, [&](NvMemFifoPushWriter& w2) { return w2.set_reference(0, 8); }) && n.reference() == 8);
  CHECK(no_violations(n.gpu.model_violations()));
}

void nv25_lagging_fetcher() {
  Nv25 n;
  CHECK(n.setup());
  n.gpu.auto_run = false;
  // Fill the ring without the pusher moving: the reservation that needs the wrap waits for GET and times out.
  uint32_t v = 0;
  while (n.ring->free() >= 2) CHECK(n.submit(2, [&](NvMemFifoPushWriter& w) { return w.set_reference(0, ++v); }));
  CHECK(n.ring->reserve(*n.userd, n.time, 2) == W::Timeout);
  // The pusher catches up during the next wait; the ring wraps and the new command is executed too.
  n.time.at(500, [&] { n.gpu.run(); });
  CHECK(n.submit(2, [&](NvMemFifoPushWriter& w) { return w.set_reference(0, ++v); }));
  n.gpu.run();
  CHECK(n.reference() == v && no_violations(n.gpu.model_violations()));
}

}  // namespace

int main() {
  gk104_init();
  gk104_nop_pushbuffers();
  gk104_semaphore_and_fences();
  gk104_software_method();
  gk104_fault_and_recovery();
  gk104_fault_recovery_failures();
  gk104_fatal_pbdma_error();
  gk104_runlist_add_remove();
  gk104_gpfifo_wrap();
  gk104_dead_gpu();
  nv25_ring_wrap();
  nv25_call_return();
  nv25_invalid_command();
  nv25_lagging_fetcher();
  return nvmftest::report("NvMemFifoDeviceTest");
}
