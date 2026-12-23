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

// NvFermiFifo against the BAR0 model of FakeNvFermiVram.hpp (with the PFIFO registers of NVC0Fermi.md 5.3 defined here) and a BAR1
// register model for USERD: the PFIFO init of 10.2 as an exact write order; a channel's RAMFC words of 10.3 and page directory, its USERD
// clear (10.4), bind / enable and the double-buffered runlist (10.8); submissions with the GPFIFO entries of 10.5, the push-buffer
// headers of 10.6 and the fence release of 10.10 (worked out by hand), the push-buffer wrap, the acquire for a cross-channel wait; the
// software object of 10.9; every branch of the PFIFO interrupt of 14.3 with the PBDMA handling of 10.7 and the MMU faults of 14.5; the
// recovery of 10.11 with the context-switch timeout through a forced fault; and the failure paths: a stuck runlist update, GPFIFO and
// push buffer that never drain, a dead GPU, allocation failure at every index of start() and create_channel(), each with everything
// undone.
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"

using namespace hardware::nv_fermi;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using nvfermitest::FakeFermiBar0;
namespace nvmf = hardware::nv_memfifo;
namespace driver = hardware::driver;

namespace {

constexpr uint64_t kBar2Bytes = 16ull << 20;
constexpr uint64_t kBar1Bytes = 64ull << 20;
constexpr uint64_t kInstanceBase = 0x2f00000;
constexpr uint64_t kUserdBar1 = 0x100000;

struct Recovery final : INvFermiEngineRecovery {
  std::vector<NvFermiEngine> calls;
  bool ok = true;
  bool reinit_engine(NvFermiEngine engine) override {
    calls.push_back(engine);
    return ok;
  }
};

struct Vblank final : INvFermiVblankRequests {
  std::vector<uint32_t> heads;
  bool ok = true;
  bool request_vblank(uint32_t head) override {
    heads.push_back(head);
    return ok;
  }
};

struct Board {
  DmaArena arena;
  FakeFermiBar0 bar0{2, 32};
  drivertest::RegisterModel bar1{"bar1", kBar1Bytes};
  FakeDriverTime time;
  NvFermiChip chip = nvfermitest::chip(0xc0);
  NvFermiMemoryConfig config;
  Recovery recovery;
  std::unique_ptr<NvFermiMemory> memory;
  std::unique_ptr<NvFermiFifo> fifo;

  Board() {
    CHECK(nvf_fb_detect(chip, bar0, &config.fb) == NvFermiStatus::Ok);
    CHECK(nvf_ltc_read_layout(chip, bar0, &config.ltc) == NvFermiStatus::Ok);
    const NvFermiBarInfo b0{0xf6000000, 16u << 20, false, false}, b1{0xe0000000, kBar1Bytes, true, true},
        b2{0xf0000000, kBar2Bytes, true, true};
    CHECK(nvf_bar_layout(b0, b1, b2, &config.bars) == NvFermiStatus::Ok);
    config.instance_view = ByteView(bar0.vram.data() + kInstanceBase, kBar2Bytes);
    drivertest::RegisterModel& r = bar0.regs;
    // Three PBDMAs answer the probe of 10.2 step 1.
    r.define(0x000204).on_write([&r](uint64_t v) { r.poke(0x000204, v & 7); });
    for (uint32_t offset : {0x002100u, 0x00259cu, 0x0025a0u, 0x040108u, 0x042108u, 0x044108u}) r.define(offset).write_one_to_clear();
    memory = std::make_unique<NvFermiMemory>(arena, chip, bar0, time);
    CHECK(memory->start(config) == NvFermiStatus::Ok);
    fifo = std::make_unique<NvFermiFifo>(arena, chip, bar0, bar1, time, *memory, recovery);
  }
  ~Board() {
    fifo.reset();
    memory.reset();
  }
  // CPU view of `va` in a channel space whose pages are system memory.
  uint32_t* words_at(uint32_t channel, uint64_t va) {
    NvFermiVm* vm = fifo->channel_vm(channel);
    if (!vm) return nullptr;
    const Optional<nvmf::NvMemFifoTranslation> t = vm->space.translate(va & ~uint64_t{0xfff});
    if (!t.has_value()) return nullptr;
    return reinterpret_cast<uint32_t*>(driver::dma_pointer(t.value().physical + (va & 0xfff)));
  }
  uint32_t ramfc(uint32_t channel, uint32_t offset) { return bar0.vram32(fifo->channel_instance(channel) + offset); }
  uint64_t gpfifo_va(uint32_t channel) { return ramfc(channel, 0x48) | (uint64_t{ramfc(channel, 0x4c) & 0xff} << 32); }
  uint32_t* runlist(uint32_t* count) {
    const std::vector<uint64_t> bases = bar0.regs.writes_to(0x002270);
    const std::vector<uint64_t> submits = bar0.regs.writes_to(0x002274);
    if (bases.empty() || submits.empty()) return nullptr;
    *count = static_cast<uint32_t>(submits.back() & 0xfffff);
    return reinterpret_cast<uint32_t*>(driver::dma_pointer((bases.back() & 0x0fffffff) << 12));
  }
};

uint32_t* gp_ring(Board& b, uint32_t channel) { return b.words_at(channel, b.gpfifo_va(channel)); }

// The push segment of GPFIFO entry `index` of `channel`.
uint32_t* segment(Board& b, uint32_t channel, uint32_t index, uint32_t* words) {
  const uint32_t* ring = gp_ring(b, channel);
  if (!ring) return nullptr;
  const uint64_t va = (ring[2 * index] & 0xfffffffcu) | (uint64_t{ring[2 * index + 1] & 0xff} << 32);
  *words = (ring[2 * index + 1] >> 10) & 0x1fffff;
  return b.words_at(channel, va);
}

// The semaphore slot a channel's fence release writes (SEMAPHOREA/B of its last push segment).
uint32_t* fence_slot(Board& b, uint32_t channel, uint32_t index) {
  uint32_t words = 0;
  const uint32_t* push = segment(b, channel, index, &words);
  if (!push || words < 6) return nullptr;
  const uint32_t* tail = push + words - 6;
  return b.words_at(channel, (uint64_t{tail[1]} << 32) | tail[2]);
}

void init_sequence() {
  Board b;
  b.bar0.regs.clear_log();
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok && b.fifo->ready());
  CHECK(b.fifo->pbdma_mask() == 7);
  const drivertest::RegisterModel& r = b.bar0.regs;
  CHECK(r.wrote_in_order({
      {0x000204, 0xffffffff}, {0x000204, 0},                               // step 1: probe, restore
      {0x000204, 7}, {0x002204, 7},                                        // step 2
      {0x002208, 0xfffffffe}, {0x00220c, 0xfffffffd}, {0x002210, 0xfffffffd}, {0x002214, 0xfffffffd},
      {0x002218, 0xfffffffb}, {0x00221c, 0xfffffffd},                      // step 3
      {0x002a04, 0xbfffffff},                                              // step 4
      {0x04013c, 0}, {0x040108, 0xffffffff}, {0x04010c, 0xfffffeff},       // step 5, PBDMA 0
      {0x04213c, 0}, {0x042108, 0xffffffff}, {0x04210c, 0xfffffeff},       // PBDMA 1
      {0x04413c, 0}, {0x044108, 0xffffffff}, {0x04410c, 0xfffffeff},       // PBDMA 2
      {0x002200, 1},                                                       // step 6
      {0x002254, 0x10000000 | (kUserdBar1 >> 12)},                         // step 7
      {0x002100, 0xffffffff}, {0x002140, 0x7fffffff}, {0x002628, 1},       // step 8
  }));
  // The USERD array is VRAM mapped through BAR1 with 4 KiB pages.
  const Optional<nvmf::NvMemFifoTranslation> t = b.memory->bar1().space.translate(kUserdBar1 + 0x7f000);
  CHECK(t.has_value() && t.value().pte.aperture == nvmf::NvMemFifoAperture::Vram && t.value().page_shift == 12);
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::BadArgument);   // twice
  b.fifo->stop();
  CHECK(!b.fifo->ready() && !b.memory->bar1().space.translate(kUserdBar1).has_value());
  CHECK(r.writes_to(0x002140).back() == 0);
  // A misaligned or out-of-range USERD address, and a GPU whose probe reads nothing.
  CHECK(b.fifo->start({kUserdBar1 + 0x800}) == NvFermiStatus::BadArgument);
  CHECK(b.fifo->start({kBar1Bytes - 0x1000}) == NvFermiStatus::BadArgument);
  b.bar0.regs.define(0x000204).on_write([&b](uint64_t) { b.bar0.regs.poke(0x000204, 0); });
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::NoDevice && !b.fifo->ready());
  CHECK(!b.memory->bar1().space.translate(kUserdBar1).has_value());
}

void channels() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  const Optional<nvmf::NvMemFifoTranslation> userd = b.memory->bar1().space.translate(kUserdBar1);
  CHECK(userd.has_value());
  const uint64_t userd_vram = userd.value().physical;
  b.bar0.regs.clear_log();
  b.bar1.clear_log();
  uint32_t id = 99;
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Ok && id == 0);
  CHECK(b.fifo->channel_state(0) == NvFermiChannelState::Live);
  const uint64_t inst = b.fifo->channel_instance(0);
  CHECK(inst >= kInstanceBase && (inst & 0xfff) == 0);

  // RAMFC (10.3).
  CHECK(b.ramfc(0, 0x000) == 0);
  CHECK(b.ramfc(0, 0x008) == static_cast<uint32_t>(userd_vram) && b.ramfc(0, 0x00c) == 0);   // VRAM target 0, slot 0
  CHECK(b.ramfc(0, 0x010) == 0x0000face);
  CHECK(b.ramfc(0, 0x030) == 0xfffff902);
  const uint64_t gp = b.gpfifo_va(0);
  CHECK(gp >= 0x100000 && (gp & 0xfff) == 0);
  CHECK((b.ramfc(0, 0x04c) >> 16) == 9);   // 512 entries
  CHECK(b.ramfc(0, 0x054) == 2 && b.ramfc(0, 0x084) == 0x20400000 && b.ramfc(0, 0x094) == 0x30000fff);
  CHECK(b.ramfc(0, 0x09c) == 0x100 && b.ramfc(0, 0x0a4) == 0x1f1f1f1f && b.ramfc(0, 0x0a8) == 0x1f1f1f1f);
  CHECK(b.ramfc(0, 0x0ac) == 0x1f && b.ramfc(0, 0x0b8) == 0xf8000000);
  CHECK(b.ramfc(0, 0x0f8) == 0x10003080 && b.ramfc(0, 0x0fc) == 0x10000010);
  // The page directory: the channel's root in VRAM (aperture 0), limit 2^40 - 1.
  const nvmf::NvMemFifoPdb pdb = b.fifo->channel_vm(0)->space.pdb().value();
  CHECK(b.ramfc(0, 0x200) == static_cast<uint32_t>(pdb.address) && b.ramfc(0, 0x204) == 0);
  CHECK(b.ramfc(0, 0x208) == 0xffffffff && b.ramfc(0, 0x20c) == 0xff);
  // The GPFIFO ring is system memory in the channel's space.
  const Optional<nvmf::NvMemFifoTranslation> ring = b.fifo->channel_vm(0)->space.translate(gp);
  CHECK(ring.has_value() && ring.value().pte.aperture == nvmf::NvMemFifoAperture::SystemCoherent);

  // USERD cleared (10.4), the BAR flush, then bind, enable and the runlist with the one channel (10.8).
  for (uint32_t offset : {0x40u, 0x44u, 0x48u, 0x4cu, 0x50u, 0x54u, 0x58u, 0x5cu, 0x60u, 0x88u, 0x8cu})
    CHECK(b.bar1.writes_to(kUserdBar1 + offset) == std::vector<uint64_t>{0});
  const drivertest::RegisterModel& r = b.bar0.regs;
  CHECK(r.wrote_in_order({{0x070000, 1}, {0x070000, 1}, {0x003000, 0xc0000000 | (inst >> 12)}, {0x003004, 0x001f0001},
                          {0x002274, 0x01f00001}}));
  CHECK((r.writes_to(0x002270).back() >> 28) == 3);
  uint32_t count = 0;
  uint32_t* list = b.runlist(&count);
  CHECK(list && count == 1 && list[0] == 0 && list[1] == 4);
  const uint64_t first_half = r.writes_to(0x002270).back();

  // A second channel: id 1, both on the runlist, built in the other half.
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Ok && id == 1);
  list = b.runlist(&count);
  CHECK(list && count == 2 && list[0] == 0 && list[1] == 4 && list[2] == 1 && list[3] == 4);
  CHECK(r.writes_to(0x002270).back() == first_half + 1);
  CHECK(b.ramfc(1, 0x008) == static_cast<uint32_t>(userd_vram + 0x1000));

  // Engine contexts (10.3): PGRAPH at 0x210 and CE0 at 0x230, VA | 4.
  CHECK(b.fifo->bind_engine_context(1, NvFermiEngine::Graph, 0x20000000) == NvFermiStatus::Ok);
  CHECK(b.ramfc(1, 0x210) == 0x20000004 && b.ramfc(1, 0x214) == 0);
  CHECK(b.fifo->bind_engine_context(1, NvFermiEngine::Ce0, 0x1234567000ull) == NvFermiStatus::Ok);
  CHECK(b.ramfc(1, 0x230) == 0x34567004 && b.ramfc(1, 0x234) == 0x12);
  CHECK(b.fifo->bind_engine_context(1, NvFermiEngine::Graph, 0x20000800) == NvFermiStatus::BadArgument);
  CHECK(b.fifo->unbind_engine_context(1, NvFermiEngine::Ce0) == NvFermiStatus::Ok && b.ramfc(1, 0x230) == 0);
  // GF100 has no second copy engine in 1.4: CE1 is refused.
  CHECK(b.fifo->bind_engine_context(1, NvFermiEngine::Ce1, 0x30000000) == (b.chip.has_copy_engine(1) ? NvFermiStatus::Ok : NvFermiStatus::BadArgument));

  // Destroy channel 0: disable, preempt, runlist without it, unbind.
  b.bar0.regs.clear_log();
  CHECK(b.fifo->destroy_channel(0) == NvFermiStatus::Ok);
  CHECK(r.wrote_in_order({{0x003004, 0x001f0000}, {0x002634, 0}, {0x002274, 0x01f00001}, {0x003000, 0}}));
  list = b.runlist(&count);
  CHECK(list && count == 1 && list[0] == 1);
  CHECK(b.fifo->channel_state(0) == NvFermiChannelState::Free);
  CHECK(b.fifo->destroy_channel(0) == NvFermiStatus::BadArgument);
  // The freed id is used again.
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Ok && id == 0);

  // Bad configurations.
  NvFermiChannelConfig bad;
  bad.gpfifo_entries = 100;
  CHECK(b.fifo->create_channel(bad, &id) == NvFermiStatus::BadArgument);
  bad = {};
  bad.push_bytes = 0x1800;
  CHECK(b.fifo->create_channel(bad, &id) == NvFermiStatus::BadArgument);
  bad = {};
  bad.vm_bytes = (1ull << 40) + 0x1000;
  CHECK(b.fifo->create_channel(bad, &id) == NvFermiStatus::BadArgument);

  // All 128 channels, then NoSpace.
  NvFermiChannelConfig small;
  small.vm_bytes = 1ull << 30;
  small.gpfifo_entries = 16;
  small.push_bytes = 0x1000;
  // Channels until instance memory (16 MiB here: a 4 KiB block and a 256 KiB small-page table each) runs out: NoSpace, nothing left over.
  uint32_t made = 2;
  NvFermiStatus last = NvFermiStatus::Ok;
  while ((last = b.fifo->create_channel(small, &id)) == NvFermiStatus::Ok) ++made;
  CHECK(last == NvFermiStatus::NoSpace && made > 32 && made < kNvfChannels);
  CHECK(b.fifo->channel_state(made) == NvFermiChannelState::Free);
  list = b.runlist(&count);
  CHECK(list && count == made && list[2 * (made - 1)] == made - 1);
  CHECK(r.violations().empty() && b.bar1.violations().empty() && b.bar0.pramin_violations == 0);

  b.fifo->stop();
  b.memory->stop();
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
}

void submissions() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  NvFermiChannelConfig config;
  config.gpfifo_entries = 16;
  config.push_bytes = 0x1000;
  uint32_t id = 0, other = 0;
  CHECK(b.fifo->create_channel(config, &id) == NvFermiStatus::Ok && id == 0);
  CHECK(b.fifo->create_channel(config, &other) == NvFermiStatus::Ok && other == 1);

  // The header forms of 10.6 as Mesa writes them.
  CHECK(nvf_push_increasing(0, 0x0100, 1) == 0x20010040);
  CHECK(nvf_push_non_increasing(3, 0x0200, 2) == 0x60026080);
  CHECK(nvf_push_immediate(7, 0x0644, 0x1fff) == 0x9fffe191);
  CHECK(nvf_push_increase_once(4, 0x0300, 3) == 0xa00380c0);
  CHECK(nvf_set_object_data(0x9097, 0) == 0x9097 && nvf_set_object_data(0x906e, 0x1f) == 0x1f906e);

  // A user segment, then the kernel's words with the fence.
  nvmf::NvMemFifoGpEntry user;
  user.address = 0x12345670;
  user.length_words = 16;
  user.subroutine = true;
  const uint32_t kernel[] = {nvf_push_increasing(0, 0x0100, 1), 0};
  NvFermiSubmission submission;
  submission.user = ArrayView<const nvmf::NvMemFifoGpEntry>(&user, 1);
  submission.kernel = ArrayView<const uint32_t>(kernel);
  uint64_t fence = 0;
  b.bar1.clear_log();
  CHECK(b.fifo->submit(id, submission, &fence) == NvFermiStatus::Ok && fence == 1);
  const uint32_t* ring = gp_ring(b, id);
  CHECK(ring && ring[0] == 0x12345670 && ring[1] == ((16u << 10) | (1u << 9)));   // LEVEL = subroutine (10.5)
  uint32_t words = 0;
  const uint32_t* push = segment(b, id, 1, &words);
  CHECK(push && words == 8 && (ring[3] & (1u << 9)) == 0);                        // the kernel's segment is main level
  CHECK(push && push[0] == 0x20010040 && push[1] == 0);
  // SEMAPHOREA-D at 0x10 (incrementing, 4 words): address high, low, payload 1, RELEASE; NON_STALL_INTERRUPT 0 (immediate).
  CHECK(push && push[2] == 0x20040004 && push[5] == 1 && push[6] == kNvfSemaphoreRelease && push[7] == 0x80000008);
  uint32_t* slot = fence_slot(b, id, 1);
  CHECK(slot != nullptr);
  CHECK(b.bar1.writes_to(kUserdBar1 + 0x8c) == std::vector<uint64_t>{2});   // GP_PUT after two entries
  CHECK(b.fifo->wait_fence(id, fence, 1000) == driver::FenceStatus::TimedOut);
  if (slot) slot[0] = 1;   // the GPU executes the release
  CHECK(b.fifo->wait_fence(id, fence, 1000) == driver::FenceStatus::Done);
  CHECK(b.fifo->timeline(id)->finished(1));
  CHECK(b.fifo->wait_fence(id, 2, 1000) == driver::FenceStatus::Failed);   // never created

  // Channel 0 waits for fence 5 of channel 1: SEMAPHORED ACQ_GEQ with the switch (0x1004) on channel 1's slot.
  CHECK(b.fifo->wait_on(id, other, 5) == NvFermiStatus::Ok);
  push = segment(b, id, 2, &words);
  CHECK(push && words == 11 && push[0] == 0x20040004 && push[3] == 5 && push[4] == kNvfSemaphoreAcquireGeq);
  const uint64_t own_slot = (uint64_t{push ? push[6] : 0} << 32) | (push ? push[7] : 0);
  const uint64_t other_slot = (uint64_t{push ? push[1] : 0} << 32) | (push ? push[2] : 0);
  CHECK(other_slot == own_slot + 16);   // slot 1 follows slot 0 in the same buffer, mapped into every channel
  CHECK(b.fifo->wait_on(id, 77, 5) == NvFermiStatus::BadArgument);

  // A segment the class cannot carry (not 4-byte aligned), and more entries than the ring holds.
  user.address = 0x1001;
  CHECK(b.fifo->submit(id, submission, &fence) == NvFermiStatus::BadArgument);
  user.address = 0x1000;
  nvmf::NvMemFifoGpEntry many[15];
  for (nvmf::NvMemFifoGpEntry& e : many) e = user;
  submission.user = ArrayView<const nvmf::NvMemFifoGpEntry>(many);
  CHECK(b.fifo->submit(id, submission, &fence) == NvFermiStatus::BadArgument);

  // The ring fills (GP_GET never moves): the wait of 2 s runs out.
  submission.user = ArrayView<const nvmf::NvMemFifoGpEntry>(&user, 1);
  NvFermiStatus status = NvFermiStatus::Ok;
  uint32_t sent = 0;
  while ((status = b.fifo->submit(id, submission, &fence)) == NvFermiStatus::Ok) ++sent;
  CHECK(status == NvFermiStatus::Timeout && sent == 6);   // 3 used, 12 free: 6 pairs, then none
  CHECK(b.time.total_delay_us() >= 2'000'000);
  b.fifo->stop();
  b.memory->stop();
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
}

void push_buffer_wrap() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  NvFermiChannelConfig config;
  config.gpfifo_entries = 64;
  config.push_bytes = 0x1000;   // 1024 words
  uint32_t id = 0;
  CHECK(b.fifo->create_channel(config, &id) == NvFermiStatus::Ok);
  std::vector<uint32_t> big(500, 0);
  NvFermiSubmission s;
  s.kernel = ArrayView<const uint32_t>(big.data(), big.size());
  uint64_t f1 = 0, f2 = 0, f3 = 0;
  CHECK(b.fifo->submit(id, s, &f1) == NvFermiStatus::Ok);
  CHECK(b.fifo->submit(id, s, &f2) == NvFermiStatus::Ok);
  // The GPU consumes the GPFIFO entries (GP_GET) but has finished nothing: no room for 506 more words.
  b.bar1.poke(kUserdBar1 + 0x88, 2);
  CHECK(b.fifo->submit(id, s, &f3) == NvFermiStatus::Timeout);
  uint32_t* slot = fence_slot(b, id, 0);
  CHECK(slot != nullptr);
  if (slot) slot[0] = 1;   // the first job finished: 506 words free at the start, but 506 are needed and the gap must stay
  CHECK(b.fifo->submit(id, s, &f3) == NvFermiStatus::Timeout);
  std::vector<uint32_t> medium(400, 0);
  s.kernel = ArrayView<const uint32_t>(medium.data(), medium.size());
  CHECK(b.fifo->submit(id, s, &f3) == NvFermiStatus::Ok && f3 == 3);
  uint32_t words = 0;
  const uint32_t* third = segment(b, id, 2, &words);
  const uint32_t* first = segment(b, id, 0, &words);
  CHECK(third && first && third == first);   // wrapped to the start of the push buffer
  // Too large for the buffer at all.
  std::vector<uint32_t> huge(1020, 0);
  s.kernel = ArrayView<const uint32_t>(huge.data(), huge.size());
  CHECK(b.fifo->submit(id, s, &f3) == NvFermiStatus::NoSpace);
  // Stopping fails what is still pending.
  driver::FenceTimeline* t = b.fifo->timeline(id);
  CHECK(t && !t->finished(3));
  b.fifo->stop();
  b.memory->stop();
  CHECK(b.arena.live_device_allocations() == 0 && b.arena.live_heap_allocations() == 0);
}

// Raises a PBDMA interrupt (10.7) on PBDMA p for `channel`.
void raise_pbdma(Board& b, uint32_t p, uint32_t channel, uint32_t status, uint32_t subc, uint32_t method, uint32_t data) {
  const uint32_t base = 0x040000 + p * 0x2000;
  b.bar0.regs.poke(base + 0x108, status);
  b.bar0.regs.poke(base + 0x10c, 0xfffffeff);
  b.bar0.regs.poke(base + 0x0c0, (subc << 16) | method);
  b.bar0.regs.poke(base + 0x0c4, data);
  b.bar0.regs.poke(base + 0x120, channel);
  b.bar0.regs.poke_bits(0x0025a0, 1u << p);
  b.bar0.regs.poke_bits(0x002100, 1u << 29);
}

void software_object() {
  Board b;
  Vblank vblank;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  uint32_t id = 0;
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Ok);
  const drivertest::RegisterModel& r = b.bar0.regs;

  raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, 0x0600, 0x1234);
  b.bar0.regs.clear_log();
  NvFermiFifoReport rep = b.fifo->interrupt();
  CHECK(rep.handled == (1u << 29) && rep.pbdmas == 2 && rep.software_methods == 1 && rep.pbdma_error_count == 0);
  CHECK(r.wrote_in_order({{0x419e00, 0x1234}, {0x0420c0, 0x80600008}, {0x042108, kNvfPbdmaEmptySubchannel}, {0x0025a0, 2}}));
  CHECK(r.writes_to(0x002100).empty());   // the PBDMA summary bit drops with 0x0025a0

  // 0x0644 with bits outside 0x001ffffe is not the software object's: reported, not fatal.
  raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, 0x0644, 0x1);
  rep = b.fifo->interrupt();
  CHECK(rep.software_methods == 0 && rep.pbdma_error_count == 1 && !rep.pbdma_errors[0].fatal);
  CHECK(rep.pbdma_errors[0].method == 0x0644 && rep.pbdma_errors[0].subchannel == 7 && rep.pbdma_errors[0].channel == id);
  CHECK(!b.fifo->recovery_pending());
  raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, 0x0644, 0x001ffffe);
  rep = b.fifo->interrupt();
  CHECK(rep.software_methods == 1 && r.writes_to(0x419e44).back() == 0x001ffffe);
  raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, 0x06ac, 0x55);
  rep = b.fifo->interrupt();
  CHECK(rep.software_methods == 1 && r.writes_to(0x419eac).back() == 0x55);

  // The vblank semaphore: address 0x12_34567890, value 7, armed on head 1 only with a display that delivers vblanks.
  for (auto [m, d] : {std::pair<uint32_t, uint32_t>{0x0400, 0x12}, {0x0404, 0x34567890}, {0x0408, 7}}) {
    raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, m, d);
    CHECK(b.fifo->interrupt().software_methods == 1);
  }
  raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, 0x040c, 1);
  CHECK(b.fifo->interrupt().pbdma_error_count == 1);   // nobody delivers vblanks
  b.fifo->set_vblank_requests(&vblank);
  raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, 0x040c, 1);
  CHECK(b.fifo->interrupt().software_methods == 1 && vblank.heads == std::vector<uint32_t>{1});
  raise_pbdma(b, 1, id, kNvfPbdmaEmptySubchannel, 7, 0x040c, 4);   // no head 4
  CHECK(b.fifo->interrupt().pbdma_error_count == 1);
  b.bar0.regs.clear_log();
  b.fifo->vblank(0);
  CHECK(r.writes_to(0x060014).empty());
  b.fifo->vblank(1);
  const uint64_t inst = b.fifo->channel_instance(id);
  CHECK(r.wrote_in_order({{0x001718, 0x80000000 | (inst >> 12)}, {0x070000, 1}, {0x070000, 1}, {0x06000c, 0x12}, {0x060010, 0x34567890},
                          {0x060014, 7}}));
  b.bar0.regs.clear_log();
  b.fifo->vblank(1);   // one release per arm
  CHECK(r.writes_to(0x060014).empty());

  // A channel without the software object reports every such method.
  NvFermiChannelConfig plain;
  plain.software_object = false;
  uint32_t second = 0;
  CHECK(b.fifo->create_channel(plain, &second) == NvFermiStatus::Ok);
  raise_pbdma(b, 0, second, kNvfPbdmaEmptySubchannel, 7, 0x0600, 1);
  CHECK(b.fifo->interrupt().pbdma_error_count == 1);
  // A bit outside 0xc67fe000 is reported, not fatal. ILLEGAL_MTHD (bit 21) is inside the mask, and so is SIGNATURE (bit 31): both queue
  // the channel for recovery.
  raise_pbdma(b, 0, second, 0x00000001u, 0, 0x1528, 0);
  rep = b.fifo->interrupt();
  CHECK(rep.pbdma_error_count == 1 && !rep.pbdma_errors[0].fatal && !b.fifo->recovery_pending());
  raise_pbdma(b, 0, second, kNvfPbdmaIllegalMethod, 0, 0x1528, 0);
  rep = b.fifo->interrupt();
  CHECK(rep.pbdma_error_count == 1 && rep.pbdma_errors[0].fatal && rep.recoveries_queued == 1);
  CHECK(b.fifo->recover().channels_killed == 1);
  raise_pbdma(b, 0, id, 0x80000000u, 0, 0, 0);
  rep = b.fifo->interrupt();
  CHECK(rep.pbdma_error_count == 1 && rep.pbdma_errors[0].fatal && rep.recoveries_queued == 1);
  CHECK(r.violations().empty());
}

void recovery() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  uint32_t a = 0, c = 0;
  CHECK(b.fifo->create_channel({}, &a) == NvFermiStatus::Ok);
  CHECK(b.fifo->create_channel({}, &c) == NvFermiStatus::Ok);
  const uint32_t kernel[] = {0};
  NvFermiSubmission s;
  s.kernel = ArrayView<const uint32_t>(kernel);
  uint64_t f1 = 0, f2 = 0;
  CHECK(b.fifo->submit(a, s, &f1) == NvFermiStatus::Ok && b.fifo->submit(a, s, &f2) == NvFermiStatus::Ok);
  // PGRAPH holds channel a; the others hold channel 0x7f (none).
  for (uint32_t e = 0; e < 6; ++e) b.bar0.regs.poke(0x002640 + 4 * e, 0x7f);
  b.bar0.regs.poke(0x002640, (1u << 28) | a);
  b.bar0.regs.poke(0x00262c, 0x15);
  raise_pbdma(b, 0, a, 0x80000000u, 0, 0, 0);
  CHECK(b.fifo->interrupt().recoveries_queued == 1);
  b.bar0.regs.clear_log();
  const NvFermiRecoveryReport rep = b.fifo->recover();
  CHECK(rep.channels_killed == 1 && rep.engines_reset == 1 && rep.engines_failed == 0 && !rep.preempt_timed_out);
  CHECK(rep.runlist == NvFermiStatus::Ok);
  CHECK(b.recovery.calls == std::vector<NvFermiEngine>{NvFermiEngine::Graph});
  const drivertest::RegisterModel& r = b.bar0.regs;
  const uint32_t pgraph = nvf_unit_enable_bit(NvFermiUnit::Pgraph);
  // 10.11: block, disable, preempt, the PMC pulse, the runlist, the fault clear, unblock.
  CHECK(r.wrote_in_order({{0x002630, 1}, {0x003004 + 8 * a, 0x001f0000}, {0x002634, a}}));
  CHECK(r.wrote_in_order({{0x002634, a}, {0x002274, 0x01f00001}, {0x00262c, 0x15}, {0x002630, 0}}));
  const std::vector<uint64_t> pmc = r.writes_to(0x000200);
  CHECK(pmc.size() == 2 && (pmc[0] & pgraph) == 0 && (pmc[1] & pgraph) == pgraph);
  uint32_t count = 0;
  uint32_t* list = b.runlist(&count);
  CHECK(list && count == 1 && list[0] == c);
  CHECK(b.fifo->channel_state(a) == NvFermiChannelState::Dead);
  CHECK(b.fifo->wait_fence(a, f1, 10) == driver::FenceStatus::Failed && b.fifo->wait_fence(a, f2, 10) == driver::FenceStatus::Failed);
  CHECK(b.fifo->submit(a, s, &f1) == NvFermiStatus::BadArgument);
  CHECK(b.fifo->destroy_channel(a) == NvFermiStatus::Ok && b.fifo->channel_state(a) == NvFermiChannelState::Free);
  CHECK(!b.fifo->recovery_pending());
  const NvFermiRecoveryReport none = b.fifo->recover();
  CHECK(none.channels_killed == 0 && none.engines_reset == 0);

  // An engine that cannot be brought back is reported.
  b.recovery.ok = false;
  b.fifo->queue_recovery(c, 1u << static_cast<uint32_t>(NvFermiEngine::Mspdec));
  const NvFermiRecoveryReport failed = b.fifo->recover();
  CHECK(failed.channels_killed == 1 && failed.engines_failed == 2);
  CHECK(r.violations().empty());
}

void mmu_faults() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  uint32_t id = 0;
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Ok);
  const uint64_t inst = b.fifo->channel_instance(id);
  const drivertest::RegisterModel& r = b.bar0.regs;

  // BAR1 (unit 4) and PEEPHOLE (unit 3) faults: BAR1's binding rewritten, 0x001718 read and written back; no channel recovered.
  b.bar0.regs.poke(0x001718, 0x80001234);
  b.bar0.regs.poke(0x002800 + 0x40, b.memory->bar1_block() >> 12);
  b.bar0.regs.poke(0x002800 + 0x4c, 0x00000040 | (0x07 << 8));   // hub, BAR_READ, reason 0
  b.bar0.regs.poke(0x00259c, (1u << 4) | (1u << 3));
  b.bar0.regs.poke_bits(0x002100, 1u << 28);
  b.bar0.regs.clear_log();
  NvFermiFifoReport rep = b.fifo->interrupt();
  CHECK(rep.fault_units == 0x18 && rep.fault_count == 2 && rep.recoveries_queued == 0);
  CHECK(std::string(rep.faults[0].engine_name) == "PEEPHOLE" && std::string(rep.faults[1].engine_name) == "BAR1");
  CHECK(std::string(rep.faults[1].client_name) == "BAR_READ" && std::string(rep.faults[1].reason_name) == "PT_NOT_PRESENT");
  CHECK(r.writes_to(0x001718) == std::vector<uint64_t>{0x80001234});
  CHECK(r.writes_to(0x001704).back() == (0x80000000 | (b.memory->bar1_block() >> 12)));
  CHECK(r.wrote_in_order({{0x00259c, 1u << 3}, {0x00259c, 1u << 4}}));
  CHECK(r.writes_to(0x002100).empty());

  // A PGRAPH fault (unit 0) of the channel: PAGE_NOT_PRESENT by DISPATCH (hub), a write at 0x12_3456789a. Recovered with PGRAPH.
  b.bar0.regs.poke(0x002800, inst >> 12);
  b.bar0.regs.poke(0x002804, 0x3456789a);
  b.bar0.regs.poke(0x002808, 0x12);
  b.bar0.regs.poke(0x00280c, 0x02 | 0x40 | 0x80 | (0x04 << 8));
  b.bar0.regs.poke(0x00259c, 1);
  b.bar0.regs.poke_bits(0x002100, 1u << 28);
  rep = b.fifo->interrupt();
  CHECK(rep.fault_count == 1 && rep.faults[0].address == 0x123456789aull && rep.faults[0].instance == inst && rep.faults[0].access == 1);
  CHECK(std::string(rep.faults[0].reason_name) == "PAGE_NOT_PRESENT" && std::string(rep.faults[0].client_name) == "DISPATCH");
  CHECK(rep.recoveries_queued == 1);
  for (uint32_t e = 0; e < 6; ++e) b.bar0.regs.poke(0x002640 + 4 * e, 0x7f);   // no other engine holds the channel
  const NvFermiRecoveryReport rec = b.fifo->recover();
  CHECK(rec.channels_killed == 1 && rec.engines_reset == 1 && b.recovery.calls == std::vector<NvFermiEngine>{NvFermiEngine::Graph});

  // A GPC client name and an unknown reason.
  CHECK(std::string(nvf_mmu_fault_client_name(false, 0x0f)) == "PROP" && std::string(nvf_mmu_fault_reason_name(0x0b)) == "UNKNOWN");
  CHECK(std::string(nvf_mmu_fault_unit_name(0x15)) == "PCE0" && nvf_fifo_engine_of_fault(0x15).value() == NvFermiEngine::Ce0);
  CHECK(!nvf_fifo_engine_of_fault(0x04).has_value());
  CHECK(r.violations().empty());
}

void ctxsw_timeout() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  uint32_t id = 0;
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Ok);
  const drivertest::RegisterModel& r = b.bar0.regs;
  for (uint32_t e = 0; e < 6; ++e) b.bar0.regs.poke(0x002640 + 4 * e, 0x7f);
  // PGRAPH busy with a switch pending (bit 14) on the channel; MSVLD busy without one.
  b.bar0.regs.poke(0x002640, (1u << 28) | (1u << 14) | id);
  b.bar0.regs.poke(0x00264c, (1u << 28) | 5);
  b.bar0.regs.poke(0x00254c, 0x0a);
  b.bar0.regs.poke_bits(0x002100, 1u << 8);
  b.bar0.regs.clear_log();
  NvFermiFifoReport rep = b.fifo->interrupt();
  CHECK(rep.sched_error && rep.sched_code == 0x0a && rep.forced_engines == 1);
  CHECK(r.wrote_in_order({{0x002140, 0x7ffffeff}, {0x002100, 0x100}, {0x002a30, 0x100}}));
  CHECK(r.writes_to(0x002100).size() == 1 && r.writes_to(0x002a3c).empty());
  CHECK(std::string(nvf_sched_error_name(0x0a)) == "CTXSW_TIMEOUT");

  // The forced fault arrives (the trigger still holds bit 8): clear it, SCHED_ERROR on again, recover the channel and PGRAPH.
  b.bar0.regs.poke(0x002800, b.fifo->channel_instance(id) >> 12);
  b.bar0.regs.poke(0x00280c, 0x04);
  b.bar0.regs.poke(0x00259c, 1);
  b.bar0.regs.poke_bits(0x002100, 1u << 28);
  b.bar0.regs.clear_log();
  rep = b.fifo->interrupt();
  CHECK(r.wrote_in_order({{0x002a30, 0}, {0x002140, 0x7fffffff}, {0x00259c, 1}}));
  CHECK(rep.recoveries_queued == 1);
  const NvFermiRecoveryReport rec = b.fifo->recover();
  CHECK(rec.channels_killed == 1 && rec.engines_reset == 1);

  // Another SCHED_ERROR code is only acknowledged; a timeout with no stuck engine is too.
  b.bar0.regs.poke(0x00254c, 0x01);
  b.bar0.regs.poke_bits(0x002100, 1u << 8);
  b.bar0.regs.clear_log();
  rep = b.fifo->interrupt();
  CHECK(rep.sched_code == 1 && rep.forced_engines == 0 && r.writes_to(0x002100) == std::vector<uint64_t>{0x100});
  b.bar0.regs.poke(0x00254c, 0x0a);
  b.bar0.regs.poke(0x002640, 0x7f);
  b.bar0.regs.poke_bits(0x002100, 1u << 8);
  b.bar0.regs.clear_log();
  rep = b.fifo->interrupt();
  CHECK(rep.forced_engines == 0 && r.writes_to(0x002100) == std::vector<uint64_t>{0x100} && r.writes_to(0x002a30).empty());
  CHECK(r.violations().empty());
}

void other_interrupts() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  drivertest::RegisterModel& r = b.bar0.regs;

  // BIND_ERROR with its code, PIO, CHSW, FB_FLUSH_TIMEOUT, LB_ERROR, DROPPED_MMU_FAULT: each written back.
  r.poke(0x00252c, 0x0b);
  r.poke(0x00256c, 0x77);
  r.poke(0x00258c, 0x1);
  r.poke(0x002100, (1u << 0) | (1u << 4) | (1u << 16) | (1u << 23) | (1u << 24) | (1u << 27));
  r.clear_log();
  NvFermiFifoReport rep = b.fifo->interrupt();
  CHECK(rep.bind_error && rep.bind_code == 0x0b && std::string(nvf_bind_error_name(rep.bind_code)) == "CHANNEL_RUNNABLE");
  CHECK(rep.pio_error && rep.chsw_error && rep.chsw_detail == 0x77 && rep.fb_flush_timeout && rep.lb_error && rep.lb_source == 1);
  CHECK(rep.dropped_fault && rep.masked == 0);
  CHECK(r.writes_to(0x002100) == (std::vector<uint64_t>{1u << 0, 1u << 4, 1u << 16, 1u << 23, 1u << 24, 1u << 27}));
  CHECK(r.peek(0x002100) == 0);

  // RUNLIST: the update event and an error bit, both written back.
  r.poke(0x002a00, (1u << 28) | 1);
  r.poke(0x002100, 1u << 30);
  rep = b.fifo->interrupt();
  CHECK(rep.runlist_events == 0x10000001 && rep.runlist_errors == 1 && r.writes_to(0x002a00).back() == 0x10000001);

  // ENGINE: off until enabled on demand (10.2 step 8). Two NOTIFY fields of engine 0 (fences woken), then an IDLE field of engine 4
  // masked out of 0x002628.
  r.poke(0x002100, 1u << 31);
  CHECK(b.fifo->interrupt().status == 0);
  b.fifo->set_non_stall(true);
  CHECK((r.peek(0x002140) >> 31) == 1);
  r.poke(0x0025a4, 1);
  r.poke(0x0025a8, 0x00000011);
  r.poke(0x002100, 1u << 31);
  r.clear_log();
  rep = b.fifo->interrupt();
  CHECK(rep.non_stall && rep.engine_errors == 0 && r.writes_to(0x0025a8) == std::vector<uint64_t>{0x11});
  CHECK(r.writes_to(0x002100).empty());
  r.poke(0x0025a4, 1u << 4);
  r.poke(0x0025b8, 0x00000004);
  r.poke(0x002628, 0x5);
  rep = b.fifo->interrupt();
  CHECK(!rep.non_stall && rep.engine_errors == 4 && r.writes_to(0x002628).back() == 1 && r.writes_to(0x0025b8).back() == 4);

  // A bit 14.3 does not name: written back and disabled.
  r.poke(0x002100, 1u << 2);
  r.clear_log();
  rep = b.fifo->interrupt();
  CHECK(rep.masked == 4 && r.writes_to(0x002100) == std::vector<uint64_t>{4} && (r.peek(0x002140) & 4) == 0);
  CHECK(nvf_pfifo_intr_name(2) == nullptr && std::string(nvf_pfifo_intr_name(29)) == "PBDMA");
  // A bit outside 0x002140 is not handled.
  r.poke(0x002100, 1u << 2);
  r.clear_log();
  rep = b.fifo->interrupt();
  CHECK(rep.status == 0 && r.writes().empty());

  // A GPU that fell off the bus: nothing written.
  r.set_dead(true);
  r.clear_log();
  rep = b.fifo->interrupt();
  CHECK(rep.device_gone && r.writes().empty());
  r.set_dead(false);
}

void runlist_timeout() {
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  const uint64_t device = b.arena.live_device_allocations(), heap = b.arena.live_heap_allocations();
  b.bar0.regs.poke(0x00227c, 1u << 20);   // the update never finishes
  uint32_t id = 0;
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Timeout);
  CHECK(b.time.total_delay_us() >= kNvfRunlistWaitUs);
  CHECK(b.fifo->channel_state(0) == NvFermiChannelState::Free);
  CHECK(b.bar0.regs.writes_to(0x003000).back() == 0 && b.bar0.regs.writes_to(0x003004).back() == 0x001f0000);
  CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
  b.bar0.regs.poke(0x00227c, 0);
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Ok && id == 0);
  // A stuck BAR flush while the channel is written.
  b.bar0.regs.define(0x070000).on_write([&b](uint64_t) { b.bar0.regs.poke(0x070000, 2); });
  CHECK(b.fifo->create_channel({}, &id) == NvFermiStatus::Timeout && b.fifo->channel_state(1) == NvFermiChannelState::Free);
}

void allocation_failures() {
  // start(): every allocation index.
  for (uint32_t n = 0;; ++n) {
    Board b;
    const uint64_t device = b.arena.live_device_allocations(), heap = b.arena.live_heap_allocations();
    b.arena.fail_after(n);
    const NvFermiStatus status = b.fifo->start({kUserdBar1});
    b.arena.clear_failures();
    if (status == NvFermiStatus::Ok) break;
    CHECK(status == NvFermiStatus::NoSpace && !b.fifo->ready());
    CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
  // create_channel(): every allocation index, everything given back each time.
  Board b;
  CHECK(b.fifo->start({kUserdBar1}) == NvFermiStatus::Ok);
  const uint64_t device = b.arena.live_device_allocations(), heap = b.arena.live_heap_allocations();
  const uint64_t instance_tables = b.memory->instance_tables().live();
  for (uint32_t n = 0;; ++n) {
    b.arena.fail_after(n);
    uint32_t id = 0;
    const NvFermiStatus status = b.fifo->create_channel({}, &id);
    b.arena.clear_failures();
    if (status == NvFermiStatus::Ok) {
      CHECK(n > 3);
      break;
    }
    CHECK(status == NvFermiStatus::NoSpace);
    CHECK(b.fifo->channel_state(0) == NvFermiChannelState::Free);
    CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
    CHECK(b.memory->instance_tables().live() == instance_tables);
    if (n > 256) {
      CHECK(false);
      break;
    }
  }
  CHECK(b.fifo->destroy_channel(0) == NvFermiStatus::Ok);
  CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
}

void fence_arithmetic() {
  CHECK(nvf_fence_extend(0, 1) == 1);
  CHECK(nvf_fence_extend(5, 3) == 3);                           // behind: the caller ignores it
  CHECK(nvf_fence_extend(0xfffffff0ull, 0x10) == 0x100000010ull);   // across the 32-bit wrap
  CHECK(nvf_fence_extend(0x100000010ull, 0xfffffff0u) == 0xfffffff0ull);
  CHECK(nvf_fence_extend(0x2fffffffeull, 0x00000002u) == 0x300000002ull);
}

}  // namespace

int main() {
  init_sequence();
  channels();
  submissions();
  push_buffer_wrap();
  software_object();
  recovery();
  mmu_faults();
  ctxsw_timeout();
  other_interrupts();
  runlist_timeout();
  allocation_failures();
  fence_arithmetic();
  return nvfermitest::report("NvFermiFifoTest");
}
