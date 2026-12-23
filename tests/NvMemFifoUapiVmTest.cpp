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

// VM_BIND operations against docs/Hardware/Nvidia/MemoryAndFifo.md 17.4 on real address spaces (NvMemFifoAddressSpace over fake GPU
// memory): every rule of an operation, the page-size choice (buffer size, alignment, system memory, chunked memory), MAP and UNMAP that
// cut existing mappings (big pages re-mapped smaller, physical addresses kept), sparse regions and UNMAP inside them, the references held
// on buffer objects, table memory running out at every allocation with nothing changed, the all-checks-first rule of run(), and random
// MAP/UNMAP runs against a page-by-page model on GP100, GM200 and GF100.
#include <map>
#include <random>
#include <vector>
#include "FakeNvMemFifoCheck.hpp"
#include "FakeNvMemFifoMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoUapiVm.hpp"

using namespace hardware::nv_memfifo;
using nvmftest::FakeGpuMemory;
using nvmftest::HostAllocator;
using A = NvMemFifoAperture;
using E = NvMemFifoErrno;

namespace {

constexpr uint64_t KiB = 1024;
constexpr uint64_t MiB = 1024 * KiB;
constexpr uint64_t GiB = 1024 * MiB;

class FakeObjects final : public INvMemFifoUapiVmBuffers {
 public:
  void add(uint32_t handle, const NvMemFifoUapiVmBuffer& b) {
    handles[handle] = b.object;
    objects[b.object] = b;
  }
  Optional<NvMemFifoUapiVmBuffer> lookup(uint32_t handle) override {
    auto it = handles.find(handle);
    if (it == handles.end()) return {};
    return Optional<NvMemFifoUapiVmBuffer>(objects[it->second]);
  }
  Optional<NvMemFifoUapiVmBuffer> object(uint64_t id) override {
    auto it = objects.find(id);
    if (it == objects.end() || refs[id] <= 0) return {};
    return Optional<NvMemFifoUapiVmBuffer>(it->second);
  }
  void reference(uint64_t id) override { ++refs[id]; }
  void release(uint64_t id) override {
    if (--refs[id] < 0) ++bad_releases;
  }
  int64_t total_refs() const {
    int64_t n = 0;
    for (const auto& [id, r] : refs) n += r;
    return n;
  }
  std::map<uint32_t, uint64_t> handles;
  std::map<uint64_t, NvMemFifoUapiVmBuffer> objects;
  std::map<uint64_t, int64_t> refs;
  int bad_releases = 0;
};

NvMemFifoUapiVmBuffer vram(uint64_t object, uint64_t size, uint8_t page_shift, uint64_t physical) {
  NvMemFifoUapiVmBuffer b;
  b.object = object;
  b.size = size;
  b.page_shift = page_shift;
  b.aperture = A::Vram;
  b.physical = physical;
  return b;
}

struct Fixture {
  explicit Fixture(uint16_t chipset, uint64_t va_bytes = 1ull << 40)
      : chip(nvmftest::chip(chipset)), memory(0x8000'0000, 64 * MiB, A::Vram), space(host, memory), client(chip) {
    NvMemFifoSpaceConfig c;
    c.start = 0;
    c.bytes = va_bytes;
    ok = space.initialize(chip, c) && client.vm_init({kKernel, 1 * GiB}) == E::Ok;
  }
  static constexpr uint64_t kKernel = 0x80'0000'0000ull >> 2;   // 128 GiB: the kernel's range
  NvMemFifoChip chip;
  HostAllocator host;
  FakeGpuMemory memory;
  NvMemFifoAddressSpace space;
  NvMemFifoUapiClient client;
  FakeObjects objects;
  bool ok = false;
};

NvMemFifoUapiVmBindOp map_op(uint32_t handle, uint64_t addr, uint64_t range, uint64_t bo_offset = 0) {
  return NvMemFifoUapiVmBindOp{kNvmfVmBindOpMap, 0, handle, 0, addr, bo_offset, range};
}
NvMemFifoUapiVmBindOp unmap_op(uint64_t addr, uint64_t range, uint32_t flags = 0) {
  return NvMemFifoUapiVmBindOp{kNvmfVmBindOpUnmap, flags, 0, 0, addr, 0, range};
}
NvMemFifoUapiVmBindOp sparse_op(uint64_t addr, uint64_t range) {
  return NvMemFifoUapiVmBindOp{kNvmfVmBindOpMap, kNvmfVmBindSparse, 0, 0, addr, 0, range};
}

E run1(NvMemFifoUapiVm& vm, const NvMemFifoUapiVmBindOp& op) { return vm.run(ArrayView<const NvMemFifoUapiVmBindOp>(&op, 1)); }

// The physical address `va` maps to, or ~0 when nothing maps it.
uint64_t phys(const NvMemFifoAddressSpace& space, uint64_t va, uint8_t* shift = nullptr) {
  const Optional<NvMemFifoTranslation> t = space.translate(va);
  if (!t.has_value()) return ~0ull;
  if (shift) *shift = t.value().page_shift;
  return t.value().physical;
}

void op_rules() {
  Fixture f(0x134);
  CHECK(f.ok);
  f.objects.add(1, vram(100, 4 * MiB, 21, 0x100'0000));
  NvMemFifoUapiVm vm(f.chip, f.host, f.space, f.client, f.objects, 4096);
  CHECK(vm.check(map_op(1, 0x1000'0000, 4 * MiB)) == E::Ok);
  NvMemFifoUapiVmBindOp op = map_op(1, 0x1000'0000, 4 * MiB);
  op.op = 2;
  CHECK(vm.check(op) == E::Einval);
  op = map_op(1, 0x1000'0000, 4 * MiB);
  op.flags = 0x200;
  CHECK(vm.check(op) == E::Einval);
  op.flags = 0;
  op.pad = 1;
  CHECK(vm.check(op) == E::Einval);
  CHECK(vm.check(map_op(1, 0x1000'0800, 0x1000)) == E::Einval);           // misaligned address
  CHECK(vm.check(map_op(1, 0x1000'0000, 0x1800)) == E::Einval);           // misaligned range
  CHECK(vm.check(map_op(1, 0x1000'0000, 0x1000, 0x800)) == E::Einval);    // misaligned bo_offset
  CHECK(vm.check(map_op(1, 0x1000'0000, 0)) == E::Einval);
  CHECK(vm.check(map_op(1, Fixture::kKernel - 0x1000, 0x2000)) == E::Einval);   // into the kernel range
  CHECK(vm.check(map_op(1, Fixture::kKernel - 0x1000, 0x1000)) == E::Ok);
  CHECK(vm.check(map_op(1, (1ull << 40) - 0x1000, 0x1000)) == E::Ok);
  CHECK(vm.check(map_op(1, (1ull << 40), 0x1000)) == E::Einval);           // beyond the space the caller made
  CHECK(vm.check(map_op(2, 0x1000'0000, 0x1000)) == E::Enoent);
  CHECK(vm.check(map_op(0, 0x1000'0000, 0x1000)) == E::Enoent);
  CHECK(vm.check(map_op(1, 0x1000'0000, 0x1000, 4 * MiB)) == E::Einval);   // bo_offset at the end
  CHECK(vm.check(map_op(1, 0x1000'0000, 4 * MiB, 0x1000)) == E::Einval);   // past the end
  CHECK(vm.check(map_op(1, 0x1000'0000, 4 * MiB - 0x1000, 0x1000)) == E::Ok);
  NvMemFifoUapiVmBindOp s = sparse_op(0x2000'0000, 2 * MiB);
  CHECK(vm.check(s) == E::Ok);
  s.handle = 1;
  CHECK(vm.check(s) == E::Einval);
  CHECK(vm.check(unmap_op(0x1000'0000, 0x1000)) == E::Ok);
  CHECK(vm.check(unmap_op(0x1000'0000, 0x1000, kNvmfVmBindSparse)) == E::Ok);
  // 16 KiB CPU pages.
  NvMemFifoUapiVm vm16(f.chip, f.host, f.space, f.client, f.objects, 16384);
  CHECK(vm16.check(map_op(1, 0x1000'1000, 0x4000)) == E::Einval);
  CHECK(vm16.check(map_op(1, 0x1000'4000, 0x4000)) == E::Ok);
  // A client on the legacy interface.
  NvMemFifoUapiClient legacy(f.chip);
  legacy.buffer_created();
  NvMemFifoUapiVm old(f.chip, f.host, f.space, legacy, f.objects, 4096);
  CHECK(old.check(map_op(1, 0x1000'0000, 0x1000)) == E::Enosys);
  // run() checks everything first: a bad second op leaves the first undone.
  const NvMemFifoUapiVmBindOp ops[2] = {map_op(1, 0x1000'0000, 4 * MiB), map_op(1, 0x1000'0000, 0x1000, 0x800)};
  CHECK(vm.run(ArrayView<const NvMemFifoUapiVmBindOp>(ops, 2)) == E::Einval);
  CHECK(vm.mapping_count() == 0 && !vm.changed() && f.objects.total_refs() == 0);
}

void page_sizes() {
  Fixture f(0x134);
  NvMemFifoUapiVm vm(f.chip, f.host, f.space, f.client, f.objects, 4096);
  NvMemFifoUapiVmBuffer big = vram(100, 8 * MiB, 21, 0x200'0000);
  CHECK(vm.choose_page_shift(big, 0x4000'0000, 4 * MiB, 0) == 21);
  CHECK(vm.choose_page_shift(big, 0x4001'0000, 4 * MiB, 0) == 16);
  CHECK(vm.choose_page_shift(big, 0x4000'0000, 4 * MiB, 0x1000) == 12);
  CHECK(vm.choose_page_shift(big, 0x4000'0000, 0x30000, 0) == 16);
  NvMemFifoUapiVmBuffer mid = vram(101, 8 * MiB, 16, 0x200'0000);
  CHECK(vm.choose_page_shift(mid, 0x4000'0000, 4 * MiB, 0) == 16);       // never larger than the buffer's
  NvMemFifoUapiVmBuffer odd = vram(102, 8 * MiB, 21, 0x201'0000);         // physical only 64 KiB aligned
  CHECK(vm.choose_page_shift(odd, 0x4000'0000, 4 * MiB, 0) == 16);
  NvMemFifoUapiVmBuffer sys = vram(103, 1 * MiB, 21, 0x10'0000);
  sys.aperture = A::SystemCoherent;
  CHECK(vm.choose_page_shift(sys, 0x4000'0000, 1 * MiB, 0) == 12);       // system memory: 4 KiB pages only
  std::vector<uint64_t> chunks = {0x300'0000, 0x310'0000};
  NvMemFifoUapiVmBuffer chunked = vram(104, 2 * MiB, 21, 0);
  chunked.chunks = ArrayView<const uint64_t>(chunks.data(), chunks.size());
  chunked.chunk_shift = 20;
  CHECK(vm.choose_page_shift(chunked, 0x4000'0000, 2 * MiB, 0) == 16);   // a 2 MiB page cannot span 1 MiB chunks

  // Mapping each and reading the pages back.
  f.objects.add(1, big);
  f.objects.add(2, chunked);
  f.objects.add(3, sys);
  std::vector<uint64_t> pages;
  for (uint64_t i = 0; i < 256; ++i) pages.push_back(0x5000'0000 + (255 - i) * 0x1000);   // scattered 4 KiB pages
  NvMemFifoUapiVmBuffer scattered = vram(105, 1 * MiB, 12, 0);
  scattered.aperture = A::SystemNonCoherent;
  scattered.chunks = ArrayView<const uint64_t>(pages.data(), pages.size());
  f.objects.add(4, scattered);
  uint8_t shift = 0;
  CHECK(run1(vm, map_op(1, 0x4000'0000, 4 * MiB, 2 * MiB)) == E::Ok);
  CHECK(phys(f.space, 0x4000'0000, &shift) == 0x220'0000 && shift == 21);
  CHECK(phys(f.space, 0x403f'f000) == 0x260'0000 - 0x1000);
  CHECK(run1(vm, map_op(2, 0x5000'0000, 2 * MiB)) == E::Ok);
  CHECK(phys(f.space, 0x5000'0000, &shift) == 0x300'0000 && shift == 16);
  CHECK(phys(f.space, 0x5010'0000) == 0x310'0000 && phys(f.space, 0x501f'0010) == 0x31f'0010);
  CHECK(run1(vm, map_op(3, 0x6000'0000, 1 * MiB)) == E::Ok);
  CHECK(phys(f.space, 0x6000'5000, &shift) == 0x10'5000 && shift == 12);
  CHECK(run1(vm, map_op(4, 0x7000'0000, 512 * KiB, 128 * KiB)) == E::Ok);
  CHECK(phys(f.space, 0x7000'0000) == pages[32] && phys(f.space, 0x7007'f000) == pages[32 + 127]);
  CHECK(vm.mapping_count() == 4 && vm.changed());
  CHECK(f.objects.refs[100] == 1 && f.objects.refs[104] == 1 && f.objects.refs[105] == 1);
  // Chunked memory with pages smaller than the chunks: one request per chunk.
  NvMemFifoUapiVmBuffer chunked4k = chunked;
  chunked4k.object = 106;
  f.objects.add(5, chunked4k);
  CHECK(run1(vm, map_op(5, 0x8000'0000, 0x108000, 0xf8000)) == E::Ok);
  CHECK(phys(f.space, 0x8000'0000, &shift) == 0x30f'8000 && shift == 12);
  CHECK(phys(f.space, 0x8000'8000) == 0x310'0000 && phys(f.space, 0x8010'7000) == 0x31f'f000);
  CHECK(phys(f.space, 0x8010'8000) == ~0ull);
  vm.clear();
  CHECK(vm.mapping_count() == 0 && f.objects.total_refs() == 0 && f.objects.bad_releases == 0);
  CHECK(phys(f.space, 0x4000'0000) == ~0ull && phys(f.space, 0x7000'0000) == ~0ull);
}

void cuts_and_replacement() {
  Fixture f(0x134);
  NvMemFifoUapiVm vm(f.chip, f.host, f.space, f.client, f.objects, 4096);
  f.objects.add(1, vram(100, 8 * MiB, 21, 0x400'0000));
  f.objects.add(2, vram(200, 1 * MiB, 16, 0x800'0000));
  CHECK(run1(vm, map_op(1, 0x1'0000'0000ull, 8 * MiB)) == E::Ok);
  uint8_t shift = 0;
  CHECK(phys(f.space, 0x1'0020'0000ull, &shift) == 0x420'0000 && shift == 21);
  // UNMAP a 4 KiB hole in the second 2 MiB page: the rest stays, mapped smaller where the alignment needs it.
  CHECK(run1(vm, unmap_op(0x1'0030'0000ull, 0x1000)) == E::Ok);
  CHECK(vm.mapping_count() == 2 && f.objects.refs[100] == 2);
  CHECK(phys(f.space, 0x1'0030'0000ull) == ~0ull);
  CHECK(phys(f.space, 0x1'002f'f000ull, &shift) == 0x42f'f000 && shift == 16);
  CHECK(phys(f.space, 0x1'0030'1000ull, &shift) == 0x430'1000 && shift == 12);
  CHECK(phys(f.space, 0x1'0040'0000ull, &shift) == 0x440'0000 && shift == 12);   // the right part starts 4 KiB in: 4 KiB pages
  CHECK(phys(f.space, 0x1'0000'0000ull, &shift) == 0x400'0000 && shift == 16);   // 3 MiB on the left: 64 KiB pages
  CHECK(phys(f.space, 0x1'0060'0000ull, &shift) == 0x460'0000 && shift == 12);
  const NvMemFifoUapiVm::Mapping* left = vm.mapping(0);
  const NvMemFifoUapiVm::Mapping* right = vm.mapping(1);
  CHECK(left->va == 0x1'0000'0000ull && left->bytes == 0x30'0000 && left->bo_offset == 0 && left->page_shift == 16);
  CHECK(right->va == 0x1'0030'1000ull && right->bo_offset == 0x30'1000 && right->bytes == 8 * MiB - 0x30'1000 && right->page_shift == 12);
  // MAP another buffer over the middle: it replaces what was there.
  CHECK(run1(vm, map_op(2, 0x1'0040'0000ull, 1 * MiB)) == E::Ok);
  CHECK(vm.mapping_count() == 4 && f.objects.refs[100] == 3 && f.objects.refs[200] == 1);
  CHECK(phys(f.space, 0x1'0040'0000ull, &shift) == 0x800'0000 && shift == 16);
  CHECK(phys(f.space, 0x1'004f'f000ull) == 0x80f'f000);
  CHECK(phys(f.space, 0x1'0050'0000ull) == 0x450'0000 && phys(f.space, 0x1'003f'f000ull) == 0x43f'f000);
  // UNMAP everything in one go.
  CHECK(run1(vm, unmap_op(0x1'0000'0000ull, 8 * MiB)) == E::Ok);
  CHECK(vm.mapping_count() == 0 && f.objects.total_refs() == 0 && f.objects.bad_releases == 0);
  CHECK(run1(vm, unmap_op(0x1'0000'0000ull, 8 * MiB)) == E::Ok);   // nothing there
  // A handle closed while mapped: the mapping keeps the object (its reference), and cutting it still finds the memory.
  CHECK(run1(vm, map_op(2, 0x2'0000'0000ull, 1 * MiB)) == E::Ok);
  f.objects.handles.erase(2);
  CHECK(run1(vm, unmap_op(0x2'0001'0000ull, 0x10000)) == E::Ok);
  CHECK(phys(f.space, 0x2'0002'0000ull) == 0x802'0000 && f.objects.refs[200] == 2);
}

void sparse() {
  Fixture f(0x134);
  NvMemFifoUapiVm vm(f.chip, f.host, f.space, f.client, f.objects, 4096);
  f.objects.add(1, vram(100, 1 * MiB, 16, 0x400'0000));
  CHECK(run1(vm, sparse_op(0x3000'0000, 4 * MiB)) == E::Ok);
  CHECK(vm.sparse_count() == 1 && f.space.sparse_count() == 1);
  CHECK(run1(vm, map_op(1, 0x3010'0000, 1 * MiB)) == E::Ok);
  CHECK(phys(f.space, 0x3010'0000) == 0x400'0000);
  CHECK(run1(vm, unmap_op(0x3010'0000, 0x10000)) == E::Ok);   // back to sparse, not unmapped
  const Optional<uint64_t> back = f.space.entry(0x3010'0000, 16);
  CHECK(back.has_value() && nvmf_decode_pte(f.chip, back.value()).sparse);
  CHECK(phys(f.space, 0x3011'0000) == 0x401'0000);
  CHECK(run1(vm, unmap_op(0x3000'0000, 2 * MiB, kNvmfVmBindSparse)) == E::Einval);   // not a region
  CHECK(run1(vm, sparse_op(0x3020'0000, 4 * MiB)) == E::Einval);                     // overlaps
  CHECK(run1(vm, sparse_op(0x4000'1000, 0x10000)) == E::Einval);                     // not big-page aligned
  CHECK(run1(vm, unmap_op(0x3000'0000, 4 * MiB, kNvmfVmBindSparse)) == E::Ok);       // the region and what is inside
  CHECK(vm.sparse_count() == 0 && f.space.sparse_count() == 0 && vm.mapping_count() == 0 && f.objects.total_refs() == 0);
  CHECK(phys(f.space, 0x3011'0000) == ~0ull);
  // No sparse entries before GM200.
  Fixture k(0xe4);
  NvMemFifoUapiVm vk(k.chip, k.host, k.space, k.client, k.objects, 4096);
  CHECK(run1(vk, sparse_op(0x3000'0000, 4 * MiB)) == E::Einval);
  // clear() takes the regions out too.
  CHECK(run1(vm, sparse_op(0x3000'0000, 4 * MiB)) == E::Ok);
  vm.clear();
  CHECK(vm.sparse_count() == 0 && f.space.sparse_count() == 0);
}

void out_of_memory() {
  // Every table allocation of a cut failing in turn: Enomem with the space as it was, until the call succeeds.
  for (int64_t n = 0;; ++n) {
    Fixture f(0x134);
    NvMemFifoUapiVm vm(f.chip, f.host, f.space, f.client, f.objects, 4096);
    f.objects.add(1, vram(100, 4 * MiB, 21, 0x400'0000));
    f.objects.add(2, vram(200, 64 * KiB, 16, 0x800'0000));
    CHECK(run1(vm, map_op(1, 0x1'0000'0000ull, 4 * MiB)) == E::Ok);
    f.memory.fail_after = n;
    const E r = run1(vm, map_op(2, 0x1'0001'0000ull, 64 * KiB));
    f.memory.fail_after = -1;
    if (r == E::Ok) {
      CHECK(phys(f.space, 0x1'0001'0000ull) == 0x800'0000 && phys(f.space, 0x1'0002'0000ull) == 0x402'0000);
      CHECK(vm.mapping_count() == 3 && f.objects.refs[100] == 2 && f.objects.refs[200] == 1);
      CHECK(n > 0);
      break;
    }
    CHECK(r == E::Enomem);
    uint8_t shift = 0;
    CHECK(phys(f.space, 0x1'0001'0000ull, &shift) == 0x401'0000 && shift == 21);   // the old 2 MiB page is still there
    CHECK(vm.mapping_count() == 1 && f.objects.refs[100] == 1 && f.objects.total_refs() == 1);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
  // A fresh MAP into an empty space failing at every allocation.
  for (int64_t n = 0;; ++n) {
    Fixture f(0x134);
    NvMemFifoUapiVm vm(f.chip, f.host, f.space, f.client, f.objects, 4096);
    f.objects.add(1, vram(100, 4 * MiB, 12, 0x400'0000));
    f.memory.fail_after = n;
    const E r = run1(vm, map_op(1, 0x1'0000'0000ull, 4 * MiB));
    f.memory.fail_after = -1;
    if (r == E::Ok) break;
    CHECK(r == E::Enomem && vm.mapping_count() == 0 && f.objects.total_refs() == 0 && phys(f.space, 0x1'0000'0000ull) == ~0ull);
    if (n > 64) {
      CHECK(false);
      break;
    }
  }
}

// Random MAP/UNMAP against a page-by-page model.
void random_runs(uint16_t chipset, uint32_t seed) {
  Fixture f(chipset);
  CHECK(f.ok);
  NvMemFifoUapiVm vm(f.chip, f.host, f.space, f.client, f.objects, 4096);
  constexpr uint64_t kBase = 0x10'0000'0000ull;
  constexpr uint64_t kWindow = 32 * MiB;
  const uint8_t big = static_cast<uint8_t>(__builtin_ctzll(f.space.big_page_bytes()));
  const bool has_2m = f.chip.mmu == NvMemFifoMmuFormat::Ver2;
  f.objects.add(1, vram(100, 8 * MiB, has_2m ? 21 : big, 0x1000'0000));
  f.objects.add(2, vram(200, 4 * MiB, big, 0x2000'0000));
  NvMemFifoUapiVmBuffer sys = vram(300, 2 * MiB, 12, 0x3000'0000);
  sys.aperture = A::SystemCoherent;
  f.objects.add(3, sys);
  std::map<uint64_t, uint64_t> model;   // page index -> physical
  std::mt19937 rng(seed);
  const uint64_t aligns[3] = {4 * KiB, uint64_t{1} << big, 2 * MiB};
  for (int step = 0; step < 600; ++step) {
    const uint64_t align = aligns[rng() % 3];
    const uint64_t va = kBase + (rng() % (kWindow / align)) * align;
    const uint32_t handle = 1 + rng() % 3;
    const NvMemFifoUapiVmBuffer& b = f.objects.objects[f.objects.handles[handle]];
    uint64_t range = (1 + rng() % 16) * align;
    uint64_t bo_offset = (rng() % (b.size / align)) * align;
    if (range > b.size - bo_offset) range = b.size - bo_offset;
    if (va + range > kBase + kWindow) range = kBase + kWindow - va;
    if (range == 0) continue;
    const bool unmap = rng() % 3 == 0;
    const E r = run1(vm, unmap ? unmap_op(va, range) : map_op(handle, va, range, bo_offset));
    CHECK(r == E::Ok);
    if (r != E::Ok) break;
    for (uint64_t off = 0; off < range; off += 4096) {
      if (unmap) model.erase((va + off) >> 12);
      else model[(va + off) >> 12] = b.physical + bo_offset + off;
    }
    // Spot checks every step, and the list kept sorted and disjoint.
    for (int k = 0; k < 24; ++k) {
      const uint64_t page = (kBase >> 12) + rng() % (kWindow >> 12);
      const auto it = model.find(page);
      const uint64_t got = phys(f.space, page << 12);
      CHECK(got == (it == model.end() ? ~0ull : it->second));
    }
    uint64_t end = 0;
    for (uint64_t i = 0; i < vm.mapping_count(); ++i) {
      const NvMemFifoUapiVm::Mapping* m = vm.mapping(i);
      CHECK(m->va >= end && m->bytes > 0);
      end = m->va + m->bytes;
    }
  }
  // Everything, once at the end, and the references match the records.
  for (uint64_t page = kBase >> 12; page < (kBase + kWindow) >> 12; ++page) {
    const auto it = model.find(page);
    const uint64_t got = phys(f.space, page << 12);
    CHECK(got == (it == model.end() ? ~0ull : it->second));
  }
  std::map<uint64_t, int64_t> held;
  for (uint64_t i = 0; i < vm.mapping_count(); ++i) ++held[vm.mapping(i)->object];
  for (const auto& [id, r] : f.objects.refs) CHECK(held[id] == r);
  vm.clear();
  CHECK(f.objects.total_refs() == 0 && f.objects.bad_releases == 0);
}

}  // namespace

int main() {
  op_rules();
  page_sizes();
  cuts_and_replacement();
  sparse();
  out_of_memory();
  random_runs(0x134, 1);
  random_runs(0x134, 7);
  random_runs(0x120, 3);
  random_runs(0xc0, 5);
  return nvmftest::report("NvMemFifoUapiVmTest");
}
