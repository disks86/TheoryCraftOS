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

// PFIFO and channels against docs/Hardware/Nvidia/NV50Tesla.md 10.2-10.10: the init and the alternating runlist buffers, a channel's
// instance block (RAMFC words, the pushbuffer DMA object, the page directory copy, RAMHT), the two-step bind and unbind of 0x2600,
// USERD, the channel VM resolved through the VRAM model, TLB flushes per bound engine, context pointers and the context kick, objects
// in RAMHT (hash from 10.7 computed here), DMA objects, the software class with its vblank release, the PFIFO pause, and the failure
// paths: runlist and pause timeouts, the hash-failed acknowledge, a context kick that never ends, a dead device, every channel id in
// use, the object area running out, and allocation failure at every index with everything given back.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "FakeNv50Vram.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Fifo.hpp"

using namespace hardware::nv_nv50;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nv50test::FakeNv50Vram;
using S = Nv50FifoStatus;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kHeap = 32 * kMiB;

mf::NvMemFifoChip memfifo(uint16_t chipset) {
  mf::NvMemFifoChip c;
  if (!mf::nvmf_describe_chip(chipset, &c)) ++nv50test::g_failed;
  return c;
}

struct Rig {
  explicit Rig(uint16_t chipset, uint64_t heap_bytes = 12 * kMiB)
      : chip(nv50test::chip(chipset)), mchip(memfifo(chipset)), bar0("bar0", 0x1000000), vram(bar0, 64 * kMiB, chipset == 0x50),
        instmem(arena, mchip, bar0, time, vram), fifo(arena, chip, chip.engines, mchip, bar0, time, instmem) {
    bar0.define(0x100c80).self_clearing(1);
    vram.bar3_bytes = heap_bytes;
    Nv50InstmemConfig c;
    c.heap_address = kHeap;
    c.heap_bytes = heap_bytes;
    c.bar1_bytes = 256 * kMiB;
    c.bar3_bytes = 16 * kMiB;
    if (instmem.start(c) != Nv50InstmemStatus::Ok) ++nv50test::g_failed;
  }
  uint32_t read(uint64_t address) const { return vram.read32(address); }
  Nv50Chip chip;
  DmaArena arena;
  mf::NvMemFifoChip mchip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNv50Vram vram;
  Nv50Instmem instmem;
  Nv50Fifo fifo;
};

// 10.7: the hash for 2^12 entries, no channel term on NV50.
uint32_t ramht_hash(uint32_t handle) {
  uint32_t h = 0;
  while (handle != 0) {
    h ^= handle & 0xfff;
    handle >>= 12;
  }
  return h;
}

uint32_t ramht_offset(uint16_t chipset) { return chipset == 0x50 ? 0x5400 : 0x5500; }
uint32_t ramfc_offset(uint16_t chipset) { return chipset == 0x50 ? 0x0000 : 0x5400; }

size_t index_of_write(const RegisterModel& bar0, uint64_t offset, uint64_t value, size_t from = 0) {
  const std::vector<RegisterModel::Write> w = bar0.writes();
  for (size_t i = from; i < w.size(); ++i) {
    if (w[i].offset == offset && w[i].value == value) return i;
  }
  return SIZE_MAX;
}

void start_and_channel(uint16_t chipset) {
  Rig r(chipset);
  const bool g80 = chipset == 0x50;
  uint32_t refused = 0;
  CHECK(r.fifo.open_channel(&refused) == S::NotReady);
  const uint32_t base_allocations = r.instmem.allocation_count();
  CHECK(r.fifo.start() == S::Ok && r.fifo.ready());
  CHECK(r.fifo.start() == S::InUse);
  // 10.2: the init, the empty runlist, CACHE1 and channel switching on.
  CHECK(r.bar0.writes_to(0x2140).size() == 1 && r.bar0.writes_to(0x2140)[0] == 0xbfffffffu);
  CHECK(r.bar0.writes_to(0x32ec).size() == 1 && r.bar0.writes_to(0x32ec)[0] == 0);
  const uint64_t empty_list = r.bar0.writes_to(0x32f4).at(0) << 12;
  CHECK(r.bar0.writes_to(0x2500).back() == 1 && r.bar0.writes_to(0x3250).back() == 1);
  CHECK(r.instmem.allocation_count() == base_allocations + 2);

  uint32_t id = 0;
  CHECK(r.fifo.open_channel(&id) == S::Ok && id == 1);
  CHECK(r.fifo.channel_open(1) && !r.fifo.channel_running(1) && r.fifo.open_channels() == 1);
  const Nv50Object block = r.fifo.instance_block(1);
  CHECK(block.valid() && block.bytes == 0x10000 && (block.address & 0xfff) == 0);
  // The page directory copy of an empty channel VM: every entry unused.
  CHECK(r.vram.read64(block.address + (g80 ? 0x1400 : 0x200)) == 0xdeadcafe00000000ull);
  CHECK(r.vram.read64(block.address + (g80 ? 0x1400 : 0x200) + 8 * 2047) == 0xdeadcafe00000000ull);
  // RAMHT is empty.
  CHECK(r.read(block.address + ramht_offset(chipset)) == 0 && r.read(block.address + ramht_offset(chipset) + 0x7ffc) == 0);

  // Start: RAMFC, USERD, bind then enable, runlist.
  r.bar0.clear_log();
  CHECK(r.fifo.start_channel(1, 0x12'3400'0000ull, 512) == S::Ok && r.fifo.channel_running(1));
  CHECK(r.fifo.start_channel(1, 0x12'3400'0000ull, 512) == S::InUse);
  const uint64_t ramfc = block.address + ramfc_offset(chipset);
  CHECK(r.read(ramfc + 0x3c) == 0x403f6078u && r.read(ramfc + 0x44) == 0x01003fffu);
  const uint32_t pushbuf = r.read(ramfc + 0x48) << 4;
  CHECK(pushbuf >= ramht_offset(chipset) + 0x8000 && pushbuf < 0x10000 && (pushbuf & 0xf) == 0);
  CHECK(r.read(ramfc + 0x50) == 0x34000000u && r.read(ramfc + 0x54) == ((9u << 16) | 0x12u));
  CHECK(r.read(ramfc + 0x60) == 0x7fffffffu && r.read(ramfc + 0x78) == 0 && r.read(ramfc + 0x7c) == 0x30000fffu);
  CHECK(r.read(ramfc + 0x80) == ((3u << 27) | (4u << 24) | (ramht_offset(chipset) >> 4)));
  if (!g80) {
    CHECK(r.read(ramfc + 0x88) == static_cast<uint32_t>((block.address + 0x4400) >> 10));
    CHECK(r.read(ramfc + 0x98) == static_cast<uint32_t>(block.address >> 12));
  }
  // The pushbuffer DMA object: VM target over the whole 40-bit space, DMA_FROM_MEMORY.
  const uint64_t pb = block.address + pushbuf;
  CHECK(r.read(pb) == 0x7fc00002u && r.read(pb + 4) == 0xffffffffu && r.read(pb + 8) == 0 && r.read(pb + 12) == 0xff000000u);
  CHECK(r.read(pb + 16) == 0 && r.read(pb + 20) == 0);
  const uint32_t table = g80 ? static_cast<uint32_t>(ramfc >> 12) : static_cast<uint32_t>(ramfc >> 8);
  const size_t userd = index_of_write(r.bar0, 0xc02000 + 0x8c, 0);
  const size_t bind = index_of_write(r.bar0, 0x2604, table);
  const size_t enable = index_of_write(r.bar0, 0x2604, table | 0x80000000u);
  const size_t count = index_of_write(r.bar0, 0x32ec, 1);
  CHECK(userd < bind && bind < enable && enable < count && count != SIZE_MAX);
  const uint64_t list = r.bar0.writes_to(0x32f4).back() << 12;
  CHECK(list != empty_list && r.read(list) == 1);
  for (uint32_t word : {0x40u, 0x44u, 0x48u, 0x4cu, 0x58u, 0x5cu, 0x60u, 0x88u}) CHECK(!r.bar0.writes_to(0xc02000 + word).empty());

  // Submission.
  CHECK(r.fifo.kick(1, 7) == S::Ok && r.bar0.writes_to(0xc0208c).back() == 7);
  CHECK(r.fifo.kick(2, 7) == S::BadArgument);

  // The channel VM: a mapping resolves through the block's page directory; no engine bound yet, so no TLB flush.
  r.bar0.clear_log();
  mf::NvMemFifoMapRequest map;
  map.va = 0x2000'0000;
  map.bytes = 0x10000;
  map.aperture = mf::NvMemFifoAperture::Vram;
  map.physical = 16 * kMiB;
  map.page_shift = 12;
  CHECK(r.fifo.vm_map(1, map) == S::Ok);
  const auto pa = r.vram.translate(block.address, 0x2000'0000 + 0x3456);
  CHECK(pa.has_value() && *pa == 16 * kMiB + 0x3456);
  CHECK(r.bar0.writes_to(0x100c80).empty());
  CHECK(r.fifo.vm_map(1, map) == S::InUse);

  // A PGRAPH context: six words at the slot, then a mapping flushes the PGRAPH TLB (client 0).
  Nv50Object image;
  CHECK(r.fifo.attach_context(1, Nv50FifoEngine::Graph, 0x8000, &image) == S::Ok && image.valid());
  CHECK(r.fifo.attach_context(1, Nv50FifoEngine::Graph, 0x8000, &image) == S::InUse);
  const uint64_t slot = block.address + (g80 ? 0x200 : 0x20);
  CHECK(r.read(slot) == 0x00190000u && r.read(slot + 4) == static_cast<uint32_t>(image.address + 0x8000 - 1));
  CHECK(r.read(slot + 8) == static_cast<uint32_t>(image.address) && r.read(slot + 12) == 0 && r.read(slot + 16) == 0);
  CHECK(r.fifo.has_context(1, Nv50FifoEngine::Graph));
  map.va = 0x3000'0000;
  CHECK(r.fifo.vm_map(1, map) == S::Ok);
  CHECK(!r.bar0.writes_to(0x100c80).empty() && r.bar0.writes_to(0x100c80).back() == 1);
  CHECK(r.fifo.vm_unmap(1, 0x3000'0000, 0x10000) == S::Ok);
  CHECK(!r.vram.translate(block.address, 0x3000'0000).has_value());
  CHECK(r.fifo.vm_unmap(1, 0x3000'0000, 0x10000) == S::Ok);   // unmapping what is not mapped is not an error (as munmap)
  CHECK(r.fifo.vm_unmap(3, 0x3000'0000, 0x10000) == S::BadArgument);

  // Objects: the 3D class with its 16-byte instance, under PFIFO pause.
  r.bar0.clear_log();
  const uint32_t handle = 0xbeef0001;
  CHECK(r.fifo.create_object(1, handle, r.chip.row->class_3d) == S::Ok);
  CHECK(r.bar0.wrote_exactly({{0x2500, 0}, {0x3250, 0}, {0x3258, 0}, {g80 ? 0x330cu : 0x70000u, 1}, {0x3250, 1}, {0x2500, 1}}));
  const Optional<uint32_t> context = r.fifo.lookup(1, handle);
  CHECK(context.has_value() && (context.value() >> 20) == 1);
  if (context.has_value()) {
    const uint64_t instance = block.address + ((context.value() & 0xfffff) << 4);
    CHECK(r.read(instance) == r.chip.row->class_3d && r.read(instance + 4) == 0 && r.read(instance + 12) == 0);
    const uint64_t entry = block.address + ramht_offset(chipset) + 8 * ramht_hash(handle);
    CHECK(r.read(entry) == handle && r.read(entry + 4) == context.value());
  }
  CHECK(r.fifo.create_object(1, handle, r.chip.class_2d) == S::Exists);
  CHECK(r.fifo.create_object(1, 0x1234, 0x9097) == S::BadArgument);   // a Fermi class
  CHECK(r.fifo.create_object(1, 0x1235, 0) == S::BadArgument);
  CHECK(r.fifo.create_object(1, 0x1236, r.chip.class_m2mf) == S::Ok);
  CHECK(r.fifo.create_object(1, 0x1237, r.chip.compute_class) == S::Ok);
  // A colliding handle probes to the next slot.
  {
    // Two handles with one hash, found with the hash of 10.7.
    uint32_t a = 0x7000'0123, b = 0;
    for (uint32_t candidate = a + 1; candidate < a + 0x100000; ++candidate) {
      if (ramht_hash(candidate) == ramht_hash(a)) {
        b = candidate;
        break;
      }
    }
    CHECK(b != 0);
    CHECK(r.fifo.create_object(1, a, r.chip.class_null) == S::Ok && r.fifo.create_object(1, b, r.chip.class_null) == S::Ok);
    const uint64_t first = block.address + ramht_offset(chipset) + 8 * ramht_hash(a);
    const uint64_t second = block.address + ramht_offset(chipset) + 8 * ((ramht_hash(a) + 1) & 0xfff);
    CHECK(r.read(first) == a && r.read(second) == b);
    CHECK(r.fifo.destroy_object(1, a) == S::Ok && r.read(first) == 0 && r.read(first + 4) == 0);
    CHECK(r.fifo.lookup(1, b).has_value() && !r.fifo.lookup(1, a).has_value());
    CHECK(r.fifo.destroy_object(1, b) == S::Ok);
  }

  // A DMA object: engine 0, 24 bytes in the object area.
  const mf::NvMemFifoDmaObject dma = mf::nvmf_dma_object_defaults(r.mchip, mf::NvMemFifoDmaTarget::Vram, 8 * kMiB, 8 * kMiB + 0xfff);
  const uint32_t sem = 0xd0000001;
  CHECK(r.fifo.create_dma_object(1, sem, dma) == S::Ok);
  const Optional<uint32_t> sem_context = r.fifo.lookup(1, sem);
  CHECK(sem_context.has_value() && (sem_context.value() >> 20) == 0);
  const uint32_t sem_offset = sem_context.has_value() ? (sem_context.value() & 0xfffff) << 4 : 0;
  CHECK(r.read(block.address + sem_offset + 4) == 8 * kMiB + 0xfff && r.read(block.address + sem_offset + 8) == 8 * kMiB);
  CHECK((r.read(block.address + sem_offset) & 0x3ffff) == 0x1003d);   // DMA_IN_MEMORY (the default), VRAM target

  // The software class: engine 0 with the placeholder instance 0x40 >> 4.
  const uint32_t sw = 0x5050;
  CHECK(r.fifo.create_object(1, sw, kNv50SoftwareClass) == S::Ok);
  CHECK(r.fifo.lookup(1, sw).has_value() && r.fifo.lookup(1, sw).value() == 4);
  CHECK(!r.fifo.bind_object(1, 2, sem));        // not a software object
  CHECK(!r.fifo.method(1, 2, 0x400, 0x10));     // nothing bound on subchannel 2
  CHECK(r.fifo.bind_object(1, 2, sw));
  CHECK(!r.fifo.method(1, 2, 0x408, 0));        // armed before a DMA object was given
  CHECK(!r.fifo.method(1, 2, 0x018c, handle));  // the 3D object is not a DMA object
  CHECK(r.fifo.method(1, 2, 0x018c, sem));
  CHECK(r.fifo.method(1, 2, 0x0400, 0x10) && r.fifo.method(1, 2, 0x0404, 0xcafe));
  CHECK(!r.fifo.method(1, 2, 0x0408, 2));       // two heads
  CHECK(!r.fifo.method(1, 2, 0x0500, 0));       // not a method of the class
  CHECK(r.fifo.method(1, 2, 0x0408, 1));
  CHECK(r.fifo.vblank_semaphore(1)->armed_head == 1);
  r.bar0.clear_log();
  CHECK(r.fifo.vblank_release(0) == 0 && r.bar0.writes().empty());
  CHECK(r.fifo.vblank_release(1) == 1);
  CHECK(r.bar0.wrote_exactly({{0x1704, static_cast<uint32_t>(block.address >> 12)},
                              {0x1710, 0x80000000u | (sem_offset >> 4)},
                              {g80 ? 0x330cu : 0x70000u, 1},
                              {g80 ? 0x1570u : 0x60010u, 0x10},
                              {g80 ? 0x1574u : 0x60014u, 0xcafe}}));
  CHECK(r.fifo.vblank_semaphore(1)->armed_head == -1 && r.fifo.vblank_release(1) == 0);
  CHECK(r.fifo.destroy_object(1, sw) == S::Ok && !r.fifo.method(1, 2, 0x0400, 0));
  CHECK(r.fifo.destroy_object(1, sw) == S::BadArgument);

  // Detach the PGRAPH context: the kick, then six zero words.
  r.bar0.clear_log();
  CHECK(r.fifo.detach_context(1, Nv50FifoEngine::Graph) == S::Ok && !r.fifo.has_context(1, Nv50FifoEngine::Graph));
  const std::vector<RegisterModel::Write> kick = r.bar0.writes();
  CHECK(kick.size() >= 4);
  if (kick.size() >= 4) {
    CHECK(kick[0].offset == (g80 ? 0xb860u : 0x2520u) && (g80 ? (kick[0].value & 1) == 1 : (kick[0].value & 0x3f) == 1));
    CHECK(kick[1].offset == 0x32fc && kick[1].value == static_cast<uint32_t>(block.address >> 12));
    CHECK(kick[2].offset == (g80 ? 0xb860u : 0x2520u) && kick[2].value == 0);
  }
  CHECK(r.read(slot) == 0 && r.read(slot + 4) == 0 && r.read(slot + 8) == 0);
  CHECK(r.fifo.detach_context(1, Nv50FifoEngine::Graph) == S::BadArgument);

  // Close: off the runlist, stopped, then unbound; everything back.
  CHECK(r.fifo.attach_context(1, Nv50FifoEngine::Graph, 0x1000, &image) == S::Ok);
  r.bar0.clear_log();
  CHECK(r.fifo.close_channel(1) == S::Ok);
  CHECK(r.bar0.writes_to(0x32ec).back() == 0);
  const size_t stop = index_of_write(r.bar0, 0x2604, table);
  const size_t unbind = index_of_write(r.bar0, 0x2604, 0);
  CHECK(index_of_write(r.bar0, 0x32ec, 0) < index_of_write(r.bar0, 0x32fc, static_cast<uint32_t>(block.address >> 12)));
  CHECK(index_of_write(r.bar0, 0x32fc, static_cast<uint32_t>(block.address >> 12)) < stop && stop < unbind && unbind != SIZE_MAX);
  CHECK(!r.fifo.channel_open(1) && r.fifo.open_channels() == 0 && r.fifo.close_channel(1) == S::BadArgument);
  CHECK(r.instmem.allocation_count() == base_allocations + 2);
  r.fifo.stop();
  CHECK(!r.fifo.ready() && r.instmem.allocation_count() == base_allocations);
  CHECK(r.bar0.violations().empty());
}

void class_routing() {
  for (uint16_t chipset : nv50test::kChipsets) {
    const Nv50Chip chip = nv50test::chip(chipset);
    const Optional<Nv50ClassInfo> gr = nv50_class_info(chip, chip.engines, chip.row->class_3d);
    CHECK(gr.has_value() && gr.value().engine == Nv50FifoEngine::Graph && gr.value().instance);
    const Optional<Nv50ClassInfo> sw = nv50_class_info(chip, chip.engines, kNv50SoftwareClass);
    CHECK(sw.has_value() && sw.value().engine == Nv50FifoEngine::Software && !sw.value().instance);
    CHECK(!nv50_class_info(chip, chip.engines, 0x9097).has_value());
    CHECK(!nv50_class_info(chip, 0, chip.row->class_3d).has_value());   // PGRAPH fused off
    for (Nv50Engine unit : {Nv50Engine::Pmpeg, Nv50Engine::Pvp, Nv50Engine::Pbsp, Nv50Engine::Pcrypt, Nv50Engine::Msvld,
                            Nv50Engine::Mspdec, Nv50Engine::Msppp, Nv50Engine::Sec, Nv50Engine::Ce0}) {
      const uint16_t cls = chip.class_of(unit);
      if (cls == 0) continue;
      const Optional<Nv50ClassInfo> info = nv50_class_info(chip, chip.engines | nv50_engine_bit(unit), cls);
      CHECK(info.has_value() && info.value().unit == unit && info.value().engine == nv50_fifo_engine(unit));
      CHECK(info.has_value() && info.value().instance == (unit == Nv50Engine::Pmpeg || unit == Nv50Engine::Pcrypt));
      CHECK(!nv50_class_info(chip, chip.engines & ~nv50_engine_bit(unit), cls).has_value());
    }
  }
  CHECK(nv50_fifo_engine(Nv50Engine::Msppp) == Nv50FifoEngine::Mpeg && nv50_fifo_engine(Nv50Engine::Sec) == Nv50FifoEngine::Crypt);
  CHECK(nv50_fifo_engine(Nv50Engine::Pmu) == Nv50FifoEngine::Count);
  CHECK(nv50_tlb_client(Nv50FifoEngine::Ce0).value() == 0xd && nv50_tlb_client(Nv50FifoEngine::Bsp).value() == 9);
  CHECK(!nv50_tlb_client(Nv50FifoEngine::Software).has_value());
}

void engine_contexts() {
  // Every FIFO engine of a VP2 chip (G84) and of a GT215 lands at its slot; the context TLB flush uses its client.
  for (uint16_t chipset : {uint16_t{0x84}, uint16_t{0xa3}}) {
    Rig r(chipset);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.open_channel(&id) == S::Ok);
    const uint64_t block = r.fifo.instance_block(id).address;
    struct Slot { Nv50FifoEngine engine; uint32_t offset; uint32_t client; };
    const Slot slots[] = {{Nv50FifoEngine::Mpeg, 0x60, 8}, {Nv50FifoEngine::Vp, 0x40, 1}, {Nv50FifoEngine::Bsp, 0x80, 9},
                          {Nv50FifoEngine::Crypt, 0xa0, 0xa}, {Nv50FifoEngine::Ce0, 0xc0, 0xd}};
    for (const Slot& s : slots) {
      bool present = false;
      for (Nv50Engine unit : {Nv50Engine::Pmpeg, Nv50Engine::Msppp, Nv50Engine::Pvp, Nv50Engine::Mspdec, Nv50Engine::Pbsp, Nv50Engine::Msvld,
                              Nv50Engine::Pcrypt, Nv50Engine::Sec, Nv50Engine::Ce0})
        present |= nv50_fifo_engine(unit) == s.engine && nv50_has(r.chip.engines, unit);
      Nv50Object image;
      if (!present) {
        CHECK(r.fifo.attach_context(id, s.engine, 0x100, &image) == S::BadArgument);
        continue;
      }
      CHECK(r.fifo.attach_context(id, s.engine, 0x100, &image) == S::Ok);
      CHECK(r.read(block + s.offset) == 0x00190000u && r.read(block + s.offset + 8) == static_cast<uint32_t>(image.address));
      r.bar0.clear_log();
      mf::NvMemFifoMapRequest map;
      map.va = 0x100000;
      map.bytes = 0x1000;
      map.physical = 8 * kMiB;
      map.page_shift = 12;
      CHECK(r.fifo.vm_map(id, map) == S::Ok);
      CHECK(index_of_write(r.bar0, 0x100c80, (s.client << 16) | 1) != SIZE_MAX);
      CHECK(r.fifo.vm_unmap(id, 0x100000, 0x1000) == S::Ok);
      r.bar0.clear_log();
      CHECK(r.fifo.detach_context(id, s.engine) == S::Ok);
      const std::vector<RegisterModel::Write> w = r.bar0.writes();
      CHECK(!w.empty() && w[0].offset == 0x2520 && (w[0].value & 0x3f) == (1u << (static_cast<uint32_t>(s.engine) - 1)));
      CHECK(r.read(block + s.offset) == 0);
    }
    CHECK(r.fifo.attach_context(id, Nv50FifoEngine::Software, 0x100, nullptr) == S::BadArgument);
    CHECK(r.fifo.close_channel(id) == S::Ok);
  }
}

void failures() {
  {   // The empty runlist never completes: start fails and gives the buffers back.
    Rig r(0x94);
    const uint32_t before = r.instmem.allocation_count();
    r.bar0.define(0x32ec).reset_value(0x100).read_only(0x100);
    CHECK(r.fifo.start() == S::Timeout && !r.fifo.ready());
    CHECK(r.instmem.allocation_count() == before);
  }
  {   // Instmem not started.
    DmaArena arena;
    RegisterModel bar0("bar0", 0x1000000);
    FakeDriverTime time;
    FakeNv50Vram vram(bar0, 64 * kMiB, false);
    const mf::NvMemFifoChip mchip = memfifo(0x94);
    Nv50Instmem instmem(arena, mchip, bar0, time, vram);
    const Nv50Chip chip = nv50test::chip(0x94);
    Nv50Fifo fifo(arena, chip, chip.engines, mchip, bar0, time, instmem);
    CHECK(fifo.start() == S::NotReady && bar0.writes().empty());
  }
  {   // A runlist update that times out when a channel starts: the channel stays started (it may still be read).
    Rig r(0x94);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.open_channel(&id) == S::Ok);
    r.bar0.define(0x32ec).reset_value(0x100).read_only(0x100);
    CHECK(r.fifo.start_channel(id, 0x10000, 256) == S::Timeout && r.fifo.channel_running(id));
    CHECK(r.fifo.close_channel(id) == S::Timeout && !r.fifo.channel_open(id));
  }
  {   // Bad IB rings are refused before anything is written.
    Rig r(0x94);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.open_channel(&id) == S::Ok);
    r.bar0.clear_log();
    CHECK(r.fifo.start_channel(id, 0x10004, 256) == S::BadArgument);
    CHECK(r.fifo.start_channel(id, 0x10000, 300) == S::BadArgument);
    CHECK(r.fifo.start_channel(id, uint64_t{1} << 40, 256) == S::BadArgument);
    CHECK(r.bar0.writes_to(0x2600 + 4 * id).empty() && !r.fifo.channel_running(id));
    CHECK(r.fifo.start_channel(9, 0x10000, 256) == S::BadArgument);
  }
  {   // The pause never sees HASH_BUSY clear: the object is not created and PFIFO is resumed.
    Rig r(0x94);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.open_channel(&id) == S::Ok);
    r.bar0.define(0x3250).on_read([](uint64_t v) { return v | 0x1000; });
    CHECK(r.fifo.create_object(id, 0x42, r.chip.class_2d) == S::Timeout);
    CHECK(!r.fifo.lookup(id, 0x42).has_value());
    CHECK(r.bar0.writes_to(0x2500).back() == 1 && (r.bar0.writes_to(0x3250).back() & 1) == 1);
    CHECK(r.time.total_delay_us() >= 2'000'000);
    // HASH_FAILED is acknowledged.
    r.bar0.define(0x3250).on_read([](uint64_t v) { return (v & ~uint64_t{0x1000}) | 0x10; });
    r.bar0.clear_log();
    CHECK(r.fifo.create_object(id, 0x42, r.chip.class_2d) == S::Ok);
    CHECK(r.bar0.writes_to(0x2100).size() == 1 && r.bar0.writes_to(0x2100)[0] == 1);
    CHECK(index_of_write(r.bar0, 0x2100, 1) < index_of_write(r.bar0, 0x3258, 0));
    r.bar0.define(0x3250).on_read([](uint64_t v) { return v; });
    CHECK(r.fifo.close_channel(id) == S::Ok);
  }
  {   // The context kick never answers: reported, but the context is gone.
    Rig r(0x50);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.open_channel(&id) == S::Ok);
    Nv50Object image;
    CHECK(r.fifo.attach_context(id, Nv50FifoEngine::Graph, 0x1000, &image) == S::Ok);
    r.bar0.define(0x32fc).on_read([](uint64_t) { return 0xffffffffull; });
    CHECK(r.fifo.detach_context(id, Nv50FifoEngine::Graph) == S::Timeout && !r.fifo.has_context(id, Nv50FifoEngine::Graph));
    CHECK(r.bar0.writes_to(0xb860).back() == 0);   // restored
    CHECK(r.fifo.close_channel(id) == S::Ok);
  }
  {   // A dead device during a pause.
    Rig r(0x94);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.open_channel(&id) == S::Ok);
    r.bar0.set_dead(true);
    CHECK(r.fifo.create_object(id, 0x42, r.chip.class_2d) == S::NoDevice);
    r.bar0.set_dead(false);
    CHECK(r.fifo.close_channel(id) == S::Ok);
  }
  {   // Every channel id in use.
    Rig r(0x94);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t opened = 0, id = 0;
    while (r.fifo.open_channel(&id) == S::Ok) ++opened;
    CHECK(opened == r.mchip.last_channel - r.mchip.first_channel + 1);
    CHECK(r.fifo.open_channel(&id) == S::NoChannel);
    CHECK(r.fifo.close_channel(5) == S::Ok && r.fifo.open_channel(&id) == S::Ok && id == 5);
    r.fifo.stop();
    CHECK(r.fifo.open_channels() == 0);
  }
  {   // The object area of the instance block runs out; destroying gives the space back.
    Rig r(0x84);
    CHECK(r.fifo.start() == S::Ok);
    uint32_t id = 0;
    CHECK(r.fifo.open_channel(&id) == S::Ok);
    const mf::NvMemFifoDmaObject dma = mf::nvmf_dma_object_defaults(r.mchip, mf::NvMemFifoDmaTarget::Vram, 0, 0xfff);
    uint32_t made = 0;
    S last = S::Ok;
    for (uint32_t h = 1; h < 2000 && last == S::Ok; ++h) {
      last = r.fifo.create_dma_object(id, h, dma);
      made += last == S::Ok;
    }
    CHECK(last == S::OutOfMemory && made > 300 && made < 400);
    CHECK(r.fifo.destroy_object(id, 1) == S::Ok && r.fifo.create_dma_object(id, 5000, dma) == S::Ok);
    CHECK(r.fifo.create_dma_object(id, 5001, dma) == S::OutOfMemory);
    CHECK(r.fifo.close_channel(id) == S::Ok);
  }
  {   // Heap allocation failing at every index of open_channel and create_object.
    bool done = false;
    for (uint32_t n = 0; n < 100 && !done; ++n) {
      Rig r(0x94);
      CHECK(r.fifo.start() == S::Ok);
      const uint32_t before = r.instmem.allocation_count();
      const uint64_t heap = r.arena.live_heap_allocations();
      r.arena.fail_after(n);
      uint32_t id = 0;
      const S opened = r.fifo.open_channel(&id);
      if (opened == S::Ok) {
        const S created = r.fifo.create_object(id, 0x77, r.chip.class_2d);
        CHECK(created == S::Ok || created == S::OutOfMemory);
        CHECK(created == S::Ok || !r.fifo.lookup(id, 0x77).has_value());
        done = created == S::Ok;
        r.arena.clear_failures();
        CHECK(r.fifo.close_channel(id) == S::Ok);
      } else {
        CHECK(opened == S::OutOfMemory);
        r.arena.clear_failures();
      }
      CHECK(r.fifo.open_channels() == 0 && r.instmem.allocation_count() == before && r.arena.live_heap_allocations() == heap);
    }
    CHECK(done);
  }
}

}  // namespace

int main() {
  for (uint16_t chipset : {uint16_t{0x50}, uint16_t{0x84}, uint16_t{0xa3}}) start_and_channel(chipset);
  class_routing();
  engine_contexts();
  failures();
  return nv50test::report("Nv50FifoTest");
}
