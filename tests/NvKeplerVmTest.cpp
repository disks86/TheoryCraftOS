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

// Kepler channel address spaces and compression tags against docs/Hardware/Nvidia/NVE0Kepler.md 9.1-9.5, 9.7 and 7.4 step 4.4: the tag
// count of 9.3 for both big-page sizes, tag ranges cleared with the CBC clear when allocated and when freed, the 9.3 mapping rules read
// back through an independent page-table walker (FakeNvKeplerVram): small and big pages, the comptag line of each PTE and the first tag
// with an offset in the memory object, the uncompressed-kind fallback when tags run out, for system memory and for small pages, VOLATILE
// for coherent system memory, PRIVILEGED and READ_ONLY; the invalidate of 9.5 (0x80000001) after each change; the instance block's VM
// words (9.4); and the refusals and failure paths (bad sizes, a CBC clear that times out, an invalidate that never finishes).
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVm.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint64_t kHeap = 32 * kMiB;
constexpr uint64_t kHeapBytes = 8 * kMiB;

struct Rig {
  explicit Rig(bool big64 = false)
      : chip(nvktest::chip(0xe4)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, 64 * kMiB, big64 ? 16 : 17),
        instmem(arena, chip, bar0, time, vram), vm(arena, instmem, &tags) {
    bar0.poke(0x100c80, 0x00ff8000u);
    vram.bar2_bytes = kHeapBytes;
    NvKeplerInstmemConfig c;
    c.heap_address = kHeap;
    c.heap_bytes = kHeapBytes;
    c.bar1_bytes = 64 * kMiB;
    c.bar2_bytes = 16 * kMiB;
    c.big_page_64k = big64;
    started = instmem.start(c) == NvKeplerStatus::Ok;
    counts.partitions = 2;
    counts.ltcs = 2;
    counts.slices = 2;
    tag_ram.tags = 128;
    tagged = tags.initialize(chip, bar0, time, counts, tag_ram, big64) == NvKeplerStatus::Ok;
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  NvKeplerInstmem instmem;
  NvKeplerLtcCounts counts;
  NvKeplerTagRam tag_ram;
  NvKeplerTagPool tags;
  NvKeplerVm vm;
  bool started = false;
  bool tagged = false;
};

uint8_t a_compressed_kind(const mf::NvMemFifoChip& chip) {
  for (uint32_t k = 1; k < 0xff; ++k) {
    if (mf::nvmf_kind_compressed(chip, static_cast<uint8_t>(k))) return static_cast<uint8_t>(k);
  }
  return 0;
}

void tag_counts() {
  // 9.3: round up to 128 KiB, then >> 16 (64 KiB big pages) or >> 17.
  CHECK(nvk_tags_for(1, false).value() == 1 && nvk_tags_for(1, true).value() == 2);
  CHECK(nvk_tags_for(0x20000, false).value() == 1 && nvk_tags_for(0x20000, true).value() == 2);
  CHECK(nvk_tags_for(0x20001, false).value() == 2 && nvk_tags_for(0x30000, true).value() == 4);
  CHECK(nvk_tags_for(64 * kMiB, false).value() == 512);
  CHECK(!nvk_tags_for(0, false).has_value());
  CHECK(!nvk_tags_for((uint64_t{1} << 17) * 0x20000 + 1, false).has_value());   // more than the 17-bit field
  CHECK(nvk_tags_for((uint64_t{1} << 17) * 0x20000, false).value() == (1u << 17));
}

void tag_pool() {
  Rig r;
  CHECK(r.started && r.tagged && r.tags.tags() == 128);
  r.bar0.clear_log();
  NvKeplerTags a, b;
  CHECK(r.tags.allocate(0x60000, &a) == NvKeplerStatus::Ok && a.count == 3);
  // Cleared on allocation (7.4 step 4.4): first, last, the clear command, every LTC x slice busy register read.
  CHECK(r.bar0.wrote_exactly({{0x17e8cc, a.first}, {0x17e8d0, a.first + 2}, {0x17e8c8, 4}}));
  for (uint32_t c = 0; c < 2; ++c) {
    for (uint32_t s = 0; s < 2; ++s) CHECK(r.bar0.read_count(0x1410c8 + c * 0x2000 + s * 0x400) >= 1);
  }
  CHECK(r.tags.allocate(0x20000, &b) == NvKeplerStatus::Ok && b.count == 1 && (b.first >= a.first + 3 || b.first + 1 <= a.first));
  CHECK(r.tags.in_use() == 2);
  r.bar0.clear_log();
  CHECK(r.tags.release(a) == NvKeplerStatus::Ok);                  // cleared again when freed (9.7 step 5)
  CHECK(r.bar0.wrote_exactly({{0x17e8cc, a.first}, {0x17e8d0, a.first + 2}, {0x17e8c8, 4}}));
  CHECK(r.tags.release(a) == NvKeplerStatus::BadArgument);         // twice
  CHECK(r.tags.release(NvKeplerTags{}) == NvKeplerStatus::BadArgument);
  // Exhaustion is an ordinary outcome.
  NvKeplerTags big;
  CHECK(r.tags.allocate(128 * 0x20000, &big) == NvKeplerStatus::OutOfMemory);
  CHECK(r.tags.release(b) == NvKeplerStatus::Ok && r.tags.in_use() == 0);
  CHECK(r.tags.allocate(128 * 0x20000, &big) == NvKeplerStatus::Ok && big.count == 128);
  CHECK(r.tags.release(big) == NvKeplerStatus::Ok);
  // A clear that never finishes: the range is given back, nothing is handed out.
  r.bar0.poke(0x1410c8 + 0x2000 + 0x400, 1);
  NvKeplerTags c;
  CHECK(r.tags.allocate(0x20000, &c) == NvKeplerStatus::Timeout && r.tags.in_use() == 0);
  r.bar0.poke(0x1410c8 + 0x2000 + 0x400, 0);
  CHECK(r.tags.allocate(128 * 0x20000, &big) == NvKeplerStatus::Ok);   // all of it is still free
  // Refusals.
  NvKeplerTagPool p;
  CHECK(p.allocate(0x20000, &c) == NvKeplerStatus::BadArgument);   // not initialized
  NvKeplerTagRam none;
  CHECK(p.initialize(r.chip, r.bar0, r.time, r.counts, none, false) == NvKeplerStatus::BadArgument);
  CHECK(p.initialize(NvKeplerChip{}, r.bar0, r.time, r.counts, r.tag_ram, false) == NvKeplerStatus::UnknownChip);
  CHECK(r.tags.allocate(0, &c) == NvKeplerStatus::BadArgument);
  CHECK(r.tags.allocate(0x20000, nullptr) == NvKeplerStatus::BadArgument);
}

void maps(bool big64) {
  Rig r(big64);
  CHECK(r.started && r.tagged);
  CHECK(r.vm.initialize() == NvKeplerStatus::Ok);
  CHECK(r.vm.initialize() == NvKeplerStatus::BadState);
  const Optional<mf::NvMemFifoPdb> pdb = r.vm.pdb();
  CHECK(pdb.has_value() && pdb.value().limit == (uint64_t{1} << 40) - 1);
  const uint64_t pd = pdb.has_value() ? pdb.value().address : 0;
  const uint64_t big = big64 ? 0x10000 : 0x20000;
  const uint8_t compressed = a_compressed_kind(r.instmem.memfifo());
  CHECK(compressed != 0);

  // Small pages in VRAM, picked by the space, privileged and read-only.
  r.bar0.clear_log();
  NvKeplerMapRequest q;
  q.bytes = 0x3000;
  q.physical = 64 * kMiB + 0x5000;
  q.privileged = true;
  q.read_only = true;
  NvKeplerMapping small;
  CHECK(r.vm.map(q, &small) == NvKeplerStatus::Ok && small.page_shift == 12 && small.va >= NvKeplerVm::kVaStart);
  {
    const auto pte = r.vram.translate(pd, small.va + 0x2010);
    CHECK(pte.has_value() && pte->physical == 64 * kMiB + 0x7010 && pte->page_shift == 12 && pte->privileged && pte->read_only);
    CHECK(pte.has_value() && pte->aperture == 0 && !pte->volatile_ && pte->kind == 0);
  }
  // 9.5 after the change: the PDB, then 0x80000001.
  CHECK(r.bar0.writes_to(0x100cb8).size() == 1 && r.bar0.writes_to(0x100cb8).back() == static_cast<uint32_t>(pd >> 8));
  CHECK(r.bar0.writes_to(0x100cbc).size() == 1 && r.bar0.writes_to(0x100cbc).back() == 0x80000001u);

  // A compressed surface on big pages: its own tags, one comptag line per PTE, cleared first.
  NvKeplerMapRequest s;
  s.bytes = 4 * big;
  s.physical = 80 * kMiB;
  s.kind = compressed;
  s.compress = true;
  NvKeplerMapping surface;
  CHECK(r.vm.map(s, &surface) == NvKeplerStatus::Ok && surface.page_shift == (big64 ? 16 : 17) && surface.own_tags.valid());
  CHECK(surface.own_tags.count == (big64 ? 4u : 4u));   // 4 x 64 KiB = 256 KiB -> 4 tags; 4 x 128 KiB -> 4 tags
  for (uint64_t i = 0; i < 4; ++i) {
    const auto pte = r.vram.translate(pd, surface.va + i * big + 0x40);
    CHECK(pte.has_value() && pte->physical == 80 * kMiB + i * big + 0x40 && pte->kind == compressed);
    CHECK(pte.has_value() && pte->comptag == surface.own_tags.first + i);
  }
  CHECK(r.bar0.writes_to(0x17e8cc).back() == surface.own_tags.first);

  // A mapping of part of a memory object that owns its tags: the first tag is the object's first + (offset >> 17) (9.3).
  NvKeplerMapRequest part = s;
  part.physical = 96 * kMiB;
  part.bytes = 2 * big;
  part.object_tags = NvKeplerTags{40, 16};
  part.object_offset = 0x60000;
  NvKeplerMapping partial;
  CHECK(r.vm.map(part, &partial) == NvKeplerStatus::Ok && !partial.own_tags.valid());
  {
    const auto pte = r.vram.translate(pd, partial.va);
    CHECK(pte.has_value() && pte->comptag == 40 + 3 && pte->kind == compressed);
  }

  // No tags left: the uncompressed kind (9.3), and the mapping still succeeds.
  NvKeplerTags rest;
  CHECK(r.tags.allocate(uint64_t{128 - (big64 ? 4 : 4)} * (big64 ? 0x10000 : 0x20000), &rest) == NvKeplerStatus::Ok);
  NvKeplerMapRequest t = s;
  t.physical = 100 * kMiB;
  NvKeplerMapping fallback;
  CHECK(r.vm.map(t, &fallback) == NvKeplerStatus::Ok && !fallback.own_tags.valid());
  {
    const auto pte = r.vram.translate(pd, fallback.va);
    CHECK(pte.has_value() && pte->kind != compressed && !mf::nvmf_kind_compressed(r.instmem.memfifo(), pte->kind) && pte->comptag == 0);
  }
  // Small pages and system memory never get tags.
  NvKeplerMapRequest u = s;
  u.page_shift = 12;
  u.physical = 104 * kMiB;
  NvKeplerMapping small_compressed;
  CHECK(r.tags.release(rest) == NvKeplerStatus::Ok);
  const uint32_t in_use = r.tags.in_use();
  CHECK(r.vm.map(u, &small_compressed) == NvKeplerStatus::Ok && !small_compressed.own_tags.valid() && r.tags.in_use() == in_use);
  {
    const auto pte = r.vram.translate(pd, small_compressed.va);
    CHECK(pte.has_value() && pte->kind != compressed && pte->page_shift == 12);
  }
  // Coherent system memory: VOLATILE by default (9.3), aperture 2; non-coherent: aperture 3, not volatile.
  NvKeplerMapRequest sys;
  sys.bytes = 0x1000;
  sys.aperture = mf::NvMemFifoAperture::SystemCoherent;
  sys.physical = 0x7654000;
  NvKeplerMapping coherent, noncoherent;
  CHECK(r.vm.map(sys, &coherent) == NvKeplerStatus::Ok);
  sys.aperture = mf::NvMemFifoAperture::SystemNonCoherent;
  CHECK(r.vm.map(sys, &noncoherent) == NvKeplerStatus::Ok);
  {
    const auto pc = r.vram.translate(pd, coherent.va), pn = r.vram.translate(pd, noncoherent.va);
    CHECK(pc.has_value() && pc->aperture == 2 && pc->volatile_ && pc->physical == 0x7654000);
    CHECK(pn.has_value() && pn->aperture == 3 && !pn->volatile_);
  }
  // A fixed address.
  NvKeplerMapRequest fixed;
  fixed.va = (uint64_t{1} << 40) - big;
  fixed.bytes = big;
  fixed.physical = 110 * kMiB;
  NvKeplerMapping at, m0;
  CHECK(r.vm.map(fixed, &at) == NvKeplerStatus::Ok && at.va == fixed.va && !at.va_allocated && at.page_shift == (big64 ? 16 : 17));
  CHECK(r.vm.map(fixed, &at) != NvKeplerStatus::Ok);   // already mapped
  // Small pages below 2^39, big pages above: no PDE holds both, so the small pages still translate with big pages mapped (9.2).
  CHECK(small.va + small.bytes <= NvKeplerVm::kBigVaStart && surface.va >= NvKeplerVm::kBigVaStart);
  {
    const auto pte = r.vram.translate(pd, small.va + 0x1000);
    CHECK(pte.has_value() && pte->physical == 64 * kMiB + 0x6000);
  }
  NvKeplerMapRequest wrong_half = q;
  wrong_half.va = NvKeplerVm::kBigVaStart + 0x1000000;
  CHECK(r.vm.map(wrong_half, &m0) == NvKeplerStatus::BadArgument);   // a small page in the big half
  NvKeplerMapRequest wrong_big = fixed;
  wrong_big.va = 0x10000000;
  CHECK(r.vm.map(wrong_big, &m0) == NvKeplerStatus::BadArgument);    // a big page in the small half

  // Refusals.
  NvKeplerMapping m;
  NvKeplerMapRequest bad = q;
  bad.bytes = 0x1800;
  CHECK(r.vm.map(bad, &m) == NvKeplerStatus::BadArgument);               // not whole pages
  bad = q;
  bad.va = 0x1000;
  CHECK(r.vm.map(bad, &m) == NvKeplerStatus::BadArgument);               // inside the null guard
  bad = q;
  bad.va = (uint64_t{1} << 40) - 0x1000;
  bad.bytes = 0x2000;
  CHECK(r.vm.map(bad, &m) == NvKeplerStatus::BadArgument);               // past 2^40
  bad = q;
  bad.page_shift = 14;
  CHECK(r.vm.map(bad, &m) == NvKeplerStatus::BadArgument);
  bad = q;
  bad.physical += 0x800;
  CHECK(r.vm.map(bad, &m) == NvKeplerStatus::BadArgument);
  CHECK(r.vm.map(q, nullptr) == NvKeplerStatus::BadArgument);
  const uint64_t pages[2] = {0x1000, 0x5000};
  bad = q;
  bad.pages = ArrayView<const uint64_t>(pages);
  CHECK(r.vm.map(bad, &m) == NvKeplerStatus::BadArgument);               // a page list needs a page size, and the right count
  bad.page_shift = 12;
  bad.bytes = 0x2000;
  NvKeplerMapping scattered;
  CHECK(r.vm.map(bad, &scattered) == NvKeplerStatus::Ok);
  {
    const auto p0 = r.vram.translate(pd, scattered.va), p1 = r.vram.translate(pd, scattered.va + 0x1004);
    CHECK(p0.has_value() && p1.has_value() && p0->physical == 0x1000 && p1->physical == 0x5004);
  }

  // Unmap: the TLB is invalidated, then the tags are cleared and freed.
  r.bar0.clear_log();
  const NvKeplerTags owned = surface.own_tags;
  const uint64_t surface_va = surface.va;
  CHECK(r.vm.unmap(&surface) == NvKeplerStatus::Ok && !surface.valid());
  CHECK(!r.vram.translate(pd, surface_va).has_value());
  CHECK(r.bar0.writes_to(0x100cbc).size() == 1 && r.bar0.writes_to(0x17e8cc).size() == 1 && r.bar0.writes_to(0x17e8cc).back() == owned.first);
  {
    const auto all = r.bar0.writes();
    uint64_t invalidate_at = 0, clear_at = 0;
    for (uint64_t i = 0; i < all.size(); ++i) {
      if (all[i].offset == 0x100cbc) invalidate_at = i;
      if (all[i].offset == 0x17e8c8) clear_at = i;
    }
    CHECK(invalidate_at < clear_at);
  }
  CHECK(r.vm.unmap(&surface) == NvKeplerStatus::BadArgument);
  const uint64_t small_va = small.va;
  CHECK(r.vm.unmap(&small) == NvKeplerStatus::Ok && !r.vram.translate(pd, small_va).has_value());

  // The instance block's VM words (9.4).
  std::vector<uint8_t> block(0x1000, 0);
  CHECK(r.vm.join(ByteView(block.data(), block.size())) == NvKeplerStatus::Ok);
  uint32_t w = 0;
  CHECK(mf::nvmf_load32(ConstByteView(block.data(), block.size()), 0x200, &w) && w == static_cast<uint32_t>(pd));
  CHECK(mf::nvmf_load32(ConstByteView(block.data(), block.size()), 0x208, &w) && w == 0xffffffffu);
  CHECK(mf::nvmf_load32(ConstByteView(block.data(), block.size()), 0x20c, &w) && w == 0xff);
  CHECK(r.vm.join(ByteView(block.data(), 0x100)) == NvKeplerStatus::BadArgument);

  // An invalidate that never finishes: the mapping and its tags are taken back.
  r.bar0.define(0x100c80).read_only().reset_value(0x00ff0000u);
  const uint32_t before = r.tags.in_use();
  NvKeplerMapRequest late = s;
  late.physical = 112 * kMiB;
  NvKeplerMapping lost;
  CHECK(r.vm.map(late, &lost) == NvKeplerStatus::Timeout && r.tags.in_use() == before);
  r.vm.shutdown();
  CHECK(!r.vm.ready());
  CHECK(r.vm.map(q, &m) == NvKeplerStatus::BadArgument);
  r.instmem.stop();
  CHECK(r.arena.live_heap_allocations() == 0);
}

void not_ready() {
  DmaArena arena;
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  FakeNvKeplerVram vram(bar0, 64 * kMiB, 64 * kMiB);
  NvKeplerInstmem instmem(arena, nvktest::chip(0xe4), bar0, time, vram);
  NvKeplerVm vm(arena, instmem, nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::BadState);   // instance memory not started
  CHECK(vm.invalidate() == NvKeplerStatus::BadState);
  std::vector<uint8_t> block(0x1000, 0);
  CHECK(vm.join(ByteView(block.data(), block.size())) == NvKeplerStatus::BadState);
}

}  // namespace

int main() {
  tag_counts();
  tag_pool();
  maps(false);
  maps(true);
  not_ready();
  return nvktest::report("NvKeplerVmTest");
}
