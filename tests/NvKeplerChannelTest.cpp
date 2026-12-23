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

// Kepler channels, TSGs and runlists against docs/Hardware/Nvidia/NVE0Kepler.md 7.8 steps 4-6, 10.1-10.6: the FIFO start (USERD area
// mapped through BAR1 and named in 0x002254, every engine's runlist committed empty), the register sequence of channel creation and
// destruction, every RAMFC word of table 10.2 and the VM words of 9.4 read back from the VRAM model, the cleared USERD words, the runlist
// entries (channels, TSG headers with their fields, TSGs before plain channels) and the submit registers, TSGs on GK110 and GK208 and
// their refusal on GK104, the engine context pointer of 10.3, a submission (push words, the GPFIFO entry of 10.6, the BAR flush and
// GP_PUT in USERD through BAR1) with the push buffer reused after the host drained it, and the failure paths: runlist and preempt
// timeouts (the channel keeps its memory until a later destroy succeeds), a dead device, out of instance memory, bad arguments.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 12 * kMiB;
constexpr uint64_t kBar1 = 64 * kMiB;

struct Rig {
  explicit Rig(uint16_t chipset, uint64_t heap_bytes = kHeapBytes)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, kBar1),
        instmem(arena, chip, bar0, time, vram), vm(arena, instmem, nullptr), fifo(arena, instmem) {
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    vram.bar2_bytes = heap_bytes;
    NvKeplerInstmemConfig c;
    c.heap_address = kHeap;
    c.heap_bytes = heap_bytes;
    c.bar1_bytes = kBar1;
    c.bar2_bytes = 16 * kMiB;
    started = instmem.start(c) == NvKeplerStatus::Ok && vm.initialize() == NvKeplerStatus::Ok;
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  NvKeplerInstmem instmem;
  NvKeplerVm vm;
  NvKeplerFifoManager fifo;
  bool started = false;

  uint32_t ramfc(const NvKeplerChannel& c, uint32_t offset) { return vram.read32(c.instance().address + offset); }
  // The runlist entries last submitted for `runlist`, word 0 of each.
  std::vector<uint32_t> list(uint32_t runlist) {
    std::vector<uint32_t> words;
    const uint64_t at = fifo.runlist_address(runlist);
    for (uint32_t i = 0; i < fifo.runlist_count(runlist); ++i) {
      words.push_back(vram.read32(at + 8 * i));
      CHECK(vram.read32(at + 8 * i + 4) == 0);
    }
    return words;
  }
  uint64_t userd_bar1(const NvKeplerChannel& c) const { return fifo.userd_bar1() + uint64_t{c.id()} * 0x200; }
};

void submit_registers() {
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  CHECK(nvk_runlist_submit(bar0, time, 3, 0x12345000, mf::NvMemFifoAperture::Vram, 7) == NvKeplerStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x002270, 0x00012345}, {0x002274, 0x00300007}}));
  bar0.clear_log();
  CHECK(nvk_runlist_submit(bar0, time, 1, 0x1000, mf::NvMemFifoAperture::SystemNonCoherent, 0) == NvKeplerStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x002270, 0x30000001}, {0x002274, 0x00100000}}));
  bar0.clear_log();
  CHECK(nvk_runlist_submit(bar0, time, 16, 0x1000, mf::NvMemFifoAperture::Vram, 0) == NvKeplerStatus::BadArgument);
  CHECK(nvk_runlist_submit(bar0, time, 0, 0x1800, mf::NvMemFifoAperture::Vram, 0) == NvKeplerStatus::BadArgument);
  CHECK(nvk_runlist_submit(bar0, time, 0, uint64_t{1} << 40, mf::NvMemFifoAperture::Vram, 0) == NvKeplerStatus::BadArgument);
  CHECK(nvk_runlist_submit(bar0, time, 0, 0x1000, mf::NvMemFifoAperture::SystemCoherent, 0) == NvKeplerStatus::BadArgument);
  CHECK(nvk_runlist_submit(bar0, time, 0, 0x1000, mf::NvMemFifoAperture::Vram, 0x10000) == NvKeplerStatus::BadArgument);
  CHECK(bar0.writes().empty());
  // The pending bit of runlist 2 (0x002284 + 2 * 8, bit 20) never clears: 10 s, then Timeout.
  bar0.poke(0x002294, 0x00100000);
  CHECK(nvk_runlist_submit(bar0, time, 2, 0x1000, mf::NvMemFifoAperture::Vram, 1) == NvKeplerStatus::Timeout);
  CHECK(time.now_us() >= 10'000'000);
  bar0.set_dead(true);
  CHECK(nvk_runlist_submit(bar0, time, 2, 0x1000, mf::NvMemFifoAperture::Vram, 1) == NvKeplerStatus::DeviceLost);

  // 10.5.
  RegisterModel p("bar0", nvktest::kBar0Bytes);
  CHECK(nvk_preempt(p, time, nvktest::chip(0xe4), 5, false) == NvKeplerStatus::Ok && p.peek(0x002634) == 5);
  CHECK(nvk_preempt(p, time, nvktest::chip(0xf0), 9, true) == NvKeplerStatus::Ok && p.peek(0x002634) == 0x01000009u);
  CHECK(nvk_preempt(p, time, nvktest::chip(0xe4), 9, true) == NvKeplerStatus::BadArgument);    // no TSGs on GK104
  CHECK(nvk_preempt(p, time, nvktest::chip(0x108), 1024, false) == NvKeplerStatus::BadArgument);
  p.define(0x002634).on_write([&](uint64_t v) { p.poke(0x002634, v | 0x00100000); });
  CHECK(nvk_preempt(p, time, nvktest::chip(0xe4), 5, false) == NvKeplerStatus::Timeout);
  CHECK(nvk_runlist_block(p, 4, true) == NvKeplerStatus::Ok && p.peek(0x002630) == 0x10);
  CHECK(nvk_runlist_block(p, 4, false) == NvKeplerStatus::Ok && p.peek(0x002630) == 0);
  CHECK(nvk_runlist_clear_fault(p, 6) == NvKeplerStatus::Ok && p.peek(0x00262c) == 0x40);
  CHECK(nvk_runlist_block(p, 16, true) == NvKeplerStatus::BadArgument && nvk_runlist_clear_fault(p, 16) == NvKeplerStatus::BadArgument);

  // 10.4 TSG header fields.
  CHECK(nvk_tsg_header(5, 2, mf::NvMemFifoTimeslice{}).value() == ((2u << 26) | (128u << 18) | (3u << 14) | 0x2000u | 5u));
  CHECK(nvk_tsg_header(0xfff, 63, mf::NvMemFifoTimeslice{255, 15}).value() == ((63u << 26) | (255u << 18) | (15u << 14) | 0x2000u | 0xfffu));
  CHECK(!nvk_tsg_header(0x1000, 1, mf::NvMemFifoTimeslice{}).has_value());
  CHECK(!nvk_tsg_header(1, 0, mf::NvMemFifoTimeslice{}).has_value() && !nvk_tsg_header(1, 64, mf::NvMemFifoTimeslice{}).has_value());
  CHECK(!nvk_tsg_header(1, 1, mf::NvMemFifoTimeslice{0, 3}).has_value() && !nvk_tsg_header(1, 1, mf::NvMemFifoTimeslice{1, 16}).has_value());
}

void fifo_start() {
  for (uint16_t chipset : {uint16_t{0xe4}, uint16_t{0xf0}, uint16_t{0x108}}) {
    Rig r(chipset);
    CHECK(r.started);
    CHECK(r.fifo.start() == NvKeplerStatus::Ok && r.fifo.ready());
    // 7.8 step 4: channels x 0x200 bytes of USERD, mapped through BAR1, BAR1 address in 0x002254.
    CHECK(r.fifo.userd().bytes == uint64_t{r.chip.channels} * 0x200);
    CHECK(r.bar0.writes_to(0x002254).back() == (0x10000000u | static_cast<uint32_t>(r.fifo.userd_bar1() >> 12)));
    const uint64_t pd1 = r.vram.directory_of_block(r.instmem.bar1_block().address);
    for (uint64_t at : {uint64_t{0}, uint64_t{0x200} * 17 + 0x8c, r.fifo.userd().bytes - 4}) {
      const auto pte = r.vram.translate(pd1, r.fifo.userd_bar1() + at);
      CHECK(pte.has_value() && pte->physical == r.fifo.userd().address + at);
    }
    // Step 6: every runlist of the board's engines (0-6) committed empty, nothing else.
    const auto submits = r.bar0.writes_to(0x002274);
    CHECK(submits.size() == 7);
    for (uint32_t rl = 0; rl < 7; ++rl) {
      CHECK(r.fifo.has_runlist(rl) && r.fifo.runlist_count(rl) == 0);
      CHECK(rl < submits.size() && submits[rl] == (rl << 20));
    }
    CHECK(!r.fifo.has_runlist(7) && !r.fifo.has_runlist(16));
    CHECK(r.fifo.engine_runlist(NvKeplerEngineKind::Gr).value() == 0);
    CHECK(r.fifo.engine_runlist(NvKeplerEngineKind::Ce2).value() == 2);
    CHECK(r.fifo.start() == NvKeplerStatus::BadState);   // twice
    r.fifo.stop();
    CHECK(!r.fifo.ready());
    r.vm.shutdown();
    r.instmem.stop();
    CHECK(r.arena.live_heap_allocations() == 0);
  }
  {   // Instance memory not started.
    DmaArena arena;
    RegisterModel bar0("bar0", nvktest::kBar0Bytes);
    FakeDriverTime time;
    FakeNvKeplerVram vram(bar0, 64 * kMiB, kBar1);
    NvKeplerInstmem instmem(arena, nvktest::chip(0xe4), bar0, time, vram);
    NvKeplerFifoManager fifo(arena, instmem);
    CHECK(fifo.start() == NvKeplerStatus::BadState);
  }
  {   // No room for the USERD area (GK104: 2 MiB) in a 2 MiB heap.
    Rig r(0xe4, 2 * kMiB);
    const uint32_t before = r.instmem.allocation_count();   // the BAR blocks and the VM's root
    CHECK(r.started && r.fifo.start() == NvKeplerStatus::OutOfMemory && !r.fifo.ready());
    CHECK(r.instmem.allocation_count() == before);
  }
  {   // A runlist that never finishes its update.
    Rig r(0xe4);
    // A full start and stop first: BAR1 keeps the page tables the USERD mapping allocated, so this is the baseline.
    CHECK(r.fifo.start() == NvKeplerStatus::Ok);
    r.fifo.stop();
    const uint32_t before = r.instmem.allocation_count();
    r.bar0.poke(0x002284 + 3 * 8, 0x00100000);
    CHECK(r.fifo.start() == NvKeplerStatus::Timeout && !r.fifo.ready());
    CHECK(r.instmem.allocation_count() == before);
  }
}

void channel_life() {
  Rig r(0xe4);
  CHECK(r.started && r.fifo.start() == NvKeplerStatus::Ok);
  const uint64_t pd = r.vm.pdb().value().address;
  // The USERD slot of channel 0 starts dirty, to see the clear.
  for (uint32_t i = 0; i < 0x200; i += 4) r.vram.bar1_write32(r.fifo.userd_bar1() + i, 0xdeadbeef);
  r.bar0.clear_log();
  NvKeplerChannel ch(r.fifo, r.vm);
  NvKeplerChannelConfig config;
  config.runlist = 1;   // CE0's
  config.gpfifo_entries = 128;
  config.push_bytes = 0x2000;
  CHECK(ch.create(config) == NvKeplerStatus::Ok && ch.live() && ch.id() == 0);
  const uint32_t inst = static_cast<uint32_t>(ch.instance().address >> 12);
  // 10.2: every word of the table.
  const uint64_t userd = ch.userd_address();
  CHECK(userd == r.fifo.userd().address);
  CHECK(r.ramfc(ch, 0x08) == static_cast<uint32_t>(userd) && r.ramfc(ch, 0x0c) == static_cast<uint32_t>(userd >> 32));
  CHECK(r.ramfc(ch, 0x10) == 0x0000face && r.ramfc(ch, 0x30) == 0xfffff902u);
  CHECK(r.ramfc(ch, 0x48) == static_cast<uint32_t>(ch.gpfifo_va()));
  CHECK(r.ramfc(ch, 0x4c) == ((static_cast<uint32_t>(ch.gpfifo_va() >> 32) & 0xff) | (7u << 16)));   // log2(128) = 7
  CHECK(r.ramfc(ch, 0x84) == 0x20400000u && r.ramfc(ch, 0x94) == 0x30000fffu && r.ramfc(ch, 0x9c) == 0x100);
  CHECK(r.ramfc(ch, 0xac) == 0x1f && r.ramfc(ch, 0xb8) == 0xf8000000u && r.ramfc(ch, 0xe4) == 0x20 && r.ramfc(ch, 0xe8) == 0);
  CHECK(r.ramfc(ch, 0xf8) == 0x10003080u && r.ramfc(ch, 0xfc) == 0x10000010u);
  // 9.4 and the ring in the channel's VM.
  CHECK(r.vram.directory_of_block(ch.instance().address) == pd && r.ramfc(ch, 0x208) == 0xffffffffu && r.ramfc(ch, 0x20c) == 0xff);
  {
    const auto ring = r.vram.translate(pd, ch.gpfifo_va());
    CHECK(ring.has_value() && ring->aperture == 0);
  }
  // 10.2: the USERD words cleared (through BAR1), the others left alone.
  for (uint32_t w : {0x40u, 0x44u, 0x48u, 0x4cu, 0x50u, 0x58u, 0x5cu, 0x60u, 0x88u, 0x8cu}) CHECK(r.vram.bar1_read32(r.fifo.userd_bar1() + w) == 0);
  CHECK(r.vram.bar1_read32(r.fifo.userd_bar1() + 0x00) == 0xdeadbeef);
  // 10.1 steps 3-6: runlist field, bind, enable (bit 10), then the runlist with the channel.
  CHECK((r.bar0.peek(0x800004) & 0x000f0000u) == 0x00010000u && (r.bar0.peek(0x800004) & 0x400) != 0);
  CHECK(r.bar0.peek(0x800000) == (0x80000000u | inst));
  CHECK(r.bar0.wrote_in_order({{0x800000, 0x80000000u | inst}, {0x002270, static_cast<uint32_t>(r.fifo.runlist_address(1) >> 12)},
                               {0x002274, 0x00100001u}}));
  CHECK(r.list(1) == std::vector<uint32_t>{0});
  // The BAR write path was flushed before the host could read the block.
  CHECK(!r.bar0.writes_to(0x070000).empty());

  // 10.3: the GR context pointer (va | 4, then the high word); 0 removes it.
  CHECK(ch.bind_context(NvKeplerContextEngine::Gr, 0x0000002345678000ull) == NvKeplerStatus::Ok);
  CHECK(r.ramfc(ch, 0x210) == 0x45678004u && r.ramfc(ch, 0x214) == 0x23);
  CHECK(ch.bind_context(NvKeplerContextEngine::Msvld, 0x20000) == NvKeplerStatus::Ok && r.ramfc(ch, 0x270) == 0x20004);
  CHECK(ch.bind_context(NvKeplerContextEngine::Gr, 0) == NvKeplerStatus::Ok && r.ramfc(ch, 0x210) == 0 && r.ramfc(ch, 0x214) == 0);
  CHECK(ch.bind_context(NvKeplerContextEngine::Gr, 0x1800) == NvKeplerStatus::BadArgument);

  // A second channel on the same runlist.
  NvKeplerChannel two(r.fifo, r.vm);
  CHECK(two.create(config) == NvKeplerStatus::Ok && two.id() == 1);
  CHECK(r.list(1) == (std::vector<uint32_t>{0, 1}));
  CHECK(r.fifo.channels_in_use() == 2);

  // Submit: the words in the push buffer, a GPFIFO entry (10.6), GP_PUT through BAR1.
  const uint32_t words[3] = {0x20018000u, 0x11111111u, 0x22222222u};
  const uint64_t flushes = r.bar0.writes_to(0x070000).size();
  CHECK(ch.submit(ArrayView<const uint32_t>(words)) == NvKeplerStatus::Ok);
  {
    const auto push = r.vram.translate(pd, ch.push_va());
    CHECK(push.has_value() && r.vram.read32(push->physical) == words[0] && r.vram.read32(push->physical + 8) == words[2]);
    const auto ring = r.vram.translate(pd, ch.gpfifo_va());
    CHECK(ring.has_value() && r.vram.read32(ring->physical) == static_cast<uint32_t>(ch.push_va()));
    CHECK(ring.has_value() && r.vram.read32(ring->physical + 4) == ((static_cast<uint32_t>(ch.push_va() >> 32) & 0xff) | (1u << 8) | (3u << 10)));
  }
  CHECK(r.bar0.writes_to(0x070000).size() > flushes);
  CHECK(r.vram.bar1_read32(r.userd_bar1(ch) + 0x8c) == 1);
  CHECK(!ch.idle());
  // The host fetches it (GP_GET = 1): idle.
  r.vram.bar1_write32(r.userd_bar1(ch) + 0x88, 1);
  CHECK(ch.idle());
  // Fill the 8 KiB push buffer: the next segment that does not fit waits for the host (2 s), then starts over at 0 once it drained.
  std::vector<uint32_t> big(0x700, 0x12345678u);   // 7 KiB
  CHECK(ch.submit(ArrayView<const uint32_t>(big.data(), big.size())) == NvKeplerStatus::Ok);
  CHECK(r.vram.bar1_read32(r.userd_bar1(ch) + 0x8c) == 2);
  const uint64_t t0 = r.time.now_us();
  CHECK(ch.submit(ArrayView<const uint32_t>(big.data(), big.size())) == NvKeplerStatus::Timeout);
  CHECK(r.time.now_us() - t0 >= 2'000'000);
  r.vram.bar1_write32(r.userd_bar1(ch) + 0x88, 2);
  CHECK(ch.submit(ArrayView<const uint32_t>(big.data(), big.size())) == NvKeplerStatus::Ok);
  {
    const auto ring = r.vram.translate(pd, ch.gpfifo_va() + 16);
    CHECK(ring.has_value() && r.vram.read32(ring->physical) == static_cast<uint32_t>(ch.push_va()));   // back at the start
  }
  CHECK(ch.submit(ArrayView<const uint32_t>()) == NvKeplerStatus::BadArgument);
  std::vector<uint32_t> huge(0x801, 0);
  CHECK(ch.submit(ArrayView<const uint32_t>(huge.data(), huge.size())) == NvKeplerStatus::BadArgument);

  // Destroy (10.1): disable (bit 11), preempt the channel, the runlist without it, unbind.
  r.bar0.clear_log();
  CHECK(ch.destroy() == NvKeplerStatus::Ok && !ch.live());
  CHECK((r.bar0.writes_to(0x800004).back() & 0x800) != 0);
  CHECK(r.bar0.wrote_in_order({{0x002634, 0}, {0x002274, 0x00100001u}, {0x800000, 0}}));
  CHECK(r.list(1) == std::vector<uint32_t>{1});
  CHECK(ch.destroy() == NvKeplerStatus::Ok);   // twice is nothing
  CHECK(r.fifo.channels_in_use() == 1);
  // The id is free again.
  NvKeplerChannel three(r.fifo, r.vm);
  CHECK(three.create(config) == NvKeplerStatus::Ok && three.id() == 0);
  CHECK(three.destroy() == NvKeplerStatus::Ok && two.destroy() == NvKeplerStatus::Ok);
  CHECK(r.list(1).empty());
  r.fifo.stop();
  r.vm.shutdown();
  r.instmem.stop();
  CHECK(r.arena.live_heap_allocations() == 0);
}

void tsgs() {
  {   // GK104 has none.
    Rig r(0xe4);
    CHECK(r.fifo.start() == NvKeplerStatus::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.tsg_create(0, mf::NvMemFifoTimeslice{}, &id) == NvKeplerStatus::Unsupported);
    NvKeplerChannel ch(r.fifo, r.vm);
    NvKeplerChannelConfig config;
    config.tsg = 0;
    CHECK(ch.create(config) == NvKeplerStatus::BadArgument && !ch.live());
  }
  for (uint16_t chipset : {uint16_t{0xf0}, uint16_t{0x108}}) {
    Rig r(chipset);
    CHECK(r.fifo.start() == NvKeplerStatus::Ok);
    uint32_t a = 0, b = 0;
    CHECK(r.fifo.tsg_create(0, mf::NvMemFifoTimeslice{}, &a) == NvKeplerStatus::Ok);
    CHECK(r.fifo.tsg_create(0, mf::NvMemFifoTimeslice{64, 2}, &b) == NvKeplerStatus::Ok && b != a);
    CHECK(r.fifo.tsg_create(7, mf::NvMemFifoTimeslice{}, &b) == NvKeplerStatus::BadArgument);         // no such runlist
    uint32_t c = 0;
    CHECK(r.fifo.tsg_create(0, mf::NvMemFifoTimeslice{0, 3}, &c) == NvKeplerStatus::BadArgument);     // timeout 0
    NvKeplerChannelConfig config;
    config.push_bytes = 0x1000;
    config.gpfifo_entries = 8;
    NvKeplerChannel plain(r.fifo, r.vm), a0(r.fifo, r.vm), a1(r.fifo, r.vm), b0(r.fifo, r.vm), wrong(r.fifo, r.vm);
    CHECK(plain.create(config) == NvKeplerStatus::Ok);
    config.tsg = b;
    CHECK(b0.create(config) == NvKeplerStatus::Ok);
    config.tsg = a;
    CHECK(a0.create(config) == NvKeplerStatus::Ok && a1.create(config) == NvKeplerStatus::Ok);
    CHECK(r.fifo.tsg_channels(a) == 2 && r.fifo.tsg_channels(b) == 1);
    // TSGs in id order, each header followed by its channels; plain channels last (10.4).
    const mf::NvMemFifoTimeslice def{};
    const std::vector<uint32_t> want = {nvk_tsg_header(a, 2, def).value(), a0.id(), a1.id(), nvk_tsg_header(b, 1, {64, 2}).value(), b0.id(),
                                        plain.id()};
    CHECK(r.list(0) == want);
    CHECK(r.bar0.writes_to(0x002274).back() == 6);
    // A TSG on another runlist, an unknown TSG.
    config.runlist = 1;
    CHECK(wrong.create(config) == NvKeplerStatus::BadArgument);
    config.runlist = 0;
    config.tsg = 4000;
    CHECK(wrong.create(config) == NvKeplerStatus::BadArgument);
    CHECK(r.fifo.tsg_destroy(a) == NvKeplerStatus::BadState);   // channels in it
    // Destroying a channel of a TSG preempts the TSG.
    r.bar0.clear_log();
    CHECK(a1.destroy() == NvKeplerStatus::Ok);
    CHECK(r.bar0.writes_to(0x002634).size() == 1 && r.bar0.writes_to(0x002634).back() == (0x01000000u | a));
    CHECK(r.list(0) == (std::vector<uint32_t>{nvk_tsg_header(a, 1, def).value(), a0.id(), nvk_tsg_header(b, 1, {64, 2}).value(), b0.id(),
                                               plain.id()}));
    CHECK(a0.destroy() == NvKeplerStatus::Ok && r.fifo.tsg_destroy(a) == NvKeplerStatus::Ok);
    CHECK(r.fifo.tsg_destroy(a) == NvKeplerStatus::BadArgument);
    CHECK(r.list(0) == (std::vector<uint32_t>{nvk_tsg_header(b, 1, {64, 2}).value(), b0.id(), plain.id()}));
    CHECK(b0.destroy() == NvKeplerStatus::Ok && plain.destroy() == NvKeplerStatus::Ok);
    CHECK(r.list(0).empty());
  }
}

void failures() {
  {   // Bad configurations: nothing allocated, nothing written.
    Rig r(0xe4);
    CHECK(r.fifo.start() == NvKeplerStatus::Ok);
    const uint32_t objects = r.instmem.allocation_count();
    r.bar0.clear_log();
    NvKeplerChannel ch(r.fifo, r.vm);
    NvKeplerChannelConfig c;
    c.runlist = 7;
    CHECK(ch.create(c) == NvKeplerStatus::BadArgument);
    c.runlist = 0;
    c.gpfifo_entries = 100;
    CHECK(ch.create(c) == NvKeplerStatus::BadArgument);
    c.gpfifo_entries = 1;
    CHECK(ch.create(c) == NvKeplerStatus::BadArgument);
    c.gpfifo_entries = 64;
    c.push_bytes = 0x1800;
    CHECK(ch.create(c) == NvKeplerStatus::BadArgument);
    c.push_bytes = 0;
    CHECK(ch.create(c) == NvKeplerStatus::BadArgument);
    CHECK(r.bar0.writes().empty() && r.instmem.allocation_count() == objects && r.fifo.channels_in_use() == 0);
    // Out of instance memory: everything given back.
    std::vector<NvKeplerObject> fill;
    for (;;) {
      const Optional<NvKeplerObject> o = r.instmem.allocate(0x8000, 0x1000);
      if (!o.has_value()) break;
      fill.push_back(o.value());
    }
    const uint32_t full = r.instmem.allocation_count();
    c.push_bytes = 0x1000;
    CHECK(ch.create(c) == NvKeplerStatus::OutOfMemory && !ch.live());
    CHECK(r.instmem.allocation_count() == full && r.fifo.channels_in_use() == 0 && r.bar0.writes_to(0x800000).empty());
    for (const NvKeplerObject& o : fill) CHECK(r.instmem.release(o));
    CHECK(r.instmem.allocation_count() == objects);
    CHECK(ch.submit(ArrayView<const uint32_t>()) == NvKeplerStatus::BadState);
    CHECK(ch.bind_context(NvKeplerContextEngine::Gr, 0x1000) == NvKeplerStatus::BadState);
  }
  {   // The runlist update times out on creation: the channel is taken off again but keeps its memory while the hardware may hold it.
    Rig r(0xe4);
    CHECK(r.fifo.start() == NvKeplerStatus::Ok);
    NvKeplerChannel ch(r.fifo, r.vm);
    NvKeplerChannelConfig c;
    c.push_bytes = 0x1000;
    // One cycle first: the VM keeps the page tables it allocated (MemoryAndFifo frees tables only at shutdown), so this is the baseline.
    CHECK(ch.create(c) == NvKeplerStatus::Ok && ch.destroy() == NvKeplerStatus::Ok);
    const uint32_t objects = r.instmem.allocation_count();
    r.bar0.poke(0x002284, 0x00100000);
    CHECK(ch.create(c) == NvKeplerStatus::Timeout && !ch.live());
    CHECK(r.instmem.allocation_count() > objects && r.fifo.channels_in_use() == 1);
    CHECK((r.bar0.peek(0x800004) & 0x800) != 0);   // disabled
    r.bar0.poke(0x002284, 0);
    CHECK(ch.destroy() == NvKeplerStatus::Ok);
    CHECK(r.instmem.allocation_count() == objects && r.fifo.channels_in_use() == 0 && r.bar0.peek(0x800000) == 0);
  }
  {   // A preempt that never finishes: the channel stays bound and keeps its memory; a later destroy finishes the job.
    Rig r(0xe4);
    CHECK(r.fifo.start() == NvKeplerStatus::Ok);
    NvKeplerChannel ch(r.fifo, r.vm);
    NvKeplerChannelConfig c;
    c.push_bytes = 0x1000;
    CHECK(ch.create(c) == NvKeplerStatus::Ok);
    r.bar0.define(0x002634).on_write([&](uint64_t v) { r.bar0.poke(0x002634, v | 0x00100000); });
    CHECK(ch.destroy() == NvKeplerStatus::Timeout && ch.live());
    CHECK(r.bar0.peek(0x800000) != 0 && r.list(0) == std::vector<uint32_t>{ch.id()});
    r.bar0.define(0x002634).on_write([](uint64_t) {});
    r.bar0.poke(0x002634, 0);
    CHECK(ch.destroy() == NvKeplerStatus::Ok && !ch.live() && r.list(0).empty());
  }
}

}  // namespace

int main() {
  submit_registers();
  fifo_start();
  channel_life();
  tsgs();
  failures();
  return nvktest::report("NvKeplerChannelTest");
}
