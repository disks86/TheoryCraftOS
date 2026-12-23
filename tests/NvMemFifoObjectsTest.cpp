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

// The instance-memory objects of the NvMemFifo unit and RAMHT against docs/Hardware/Nvidia/MemoryAndFifo.md 7.2, 7.3, 9.3, 9.4, 9.7 and
// 9.8: PRAMIN layouts, the three pre-NV50 GARTs and their register sequences (exact write order, the 2000 ms timeouts), every DMA-object
// layout, the NV50-family instance block, the engine-context records and their unbind, and RAMHT hashing, probing and context words.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRamht.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Tg = NvMemFifoDmaTarget;
using Ac = NvMemFifoDmaAccess;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

uint32_t word(const std::vector<uint8_t>& memory, uint64_t offset) {
  uint32_t v = 0;
  if (!nvmf_load32(ConstByteView(memory.data(), memory.size()), offset, &v)) ++nvmftest::g_failed;
  return v;
}
ByteView view(std::vector<uint8_t>& memory) { return ByteView(memory.data(), memory.size()); }

void pramin() {
  NvMemFifoPraminLayout l;
  CHECK(nvmf_pramin_layout(nvmftest::chip(0x04), 0, &l));
  CHECK(l.vbios_bytes == 0x10000 && l.ramht_offset == 0x10000 && l.ramht_bytes == 0x8000 && l.ramfc_offset == 0x18000 &&
        l.ramfc_bytes == 0x800 && l.ramro_offset == 0x18800 && l.ramro_bytes == 0x200 && l.objects_offset == 0x18a00 &&
        l.reserved_bytes == 0x80000);
  CHECK(nvmf_pramin_layout(nvmftest::chip(0x35), 0, &l) && l.objects_offset == 0x18a00);
  // NV40: 6 vertex units x 0x6aa0 + 16 KiB, x 32, + 1 MiB, rounded up to 4 KiB.
  CHECK(nvmf_pramin_layout(nvmftest::chip(0x40), 0x3f00, &l));
  CHECK(l.vertex_units == 6 && l.reserved_bytes == (((0x6aa0u * 6 + 0x4000) * 32 + 0x100000 + 0xfff) & ~0xfffu));
  CHECK(l.ramht_offset == 0x10000 && l.ramro_offset == 0x18000 && l.ramfc_offset == 0x20000 && l.ramfc_bytes == 0x20000);
  CHECK(nvmf_pramin_layout(nvmftest::chip(0x42), 0x0100, &l) && l.reserved_bytes == (((0x4f00u + 0x4000) * 32 + 0x100000 + 0xfff) & ~0xfffu));
  CHECK(nvmf_pramin_layout(nvmftest::chip(0x4c), 0x0300, &l) && l.reserved_bytes == (((0x4980u * 2 + 0x4000) * 32 + 0x100000 + 0xfff) & ~0xfffu));
  CHECK(nvmf_pramin_layout(nvmftest::chip(0x47), 0xff00, &l) && l.reserved_bytes == (((0x4a40u * 8 + 0x4000) * 32 + 0x100000 + 0xfff) & ~0xfffu));
  CHECK(!nvmf_pramin_layout(nvmftest::chip(0x50), 0, &l));
}

void nv04_gart() {
  std::vector<uint8_t> gart(8 + 4 * 16, 0);
  CHECK(nvmf_nv04_gart_header(view(gart), 16));
  CHECK(word(gart, 0) == 0x0002103d && word(gart, 4) == 16 * 4096 - 1);
  CHECK(nvmf_nv04_gart_set(view(gart), 3, 0x12345000));
  CHECK(word(gart, 8 + 12) == (0x12345000u | 3));
  CHECK(!nvmf_nv04_gart_set(view(gart), 16, 0x1000));               // past the list
  CHECK(!nvmf_nv04_gart_set(view(gart), 1, 0x100000000ull));        // 32-bit DMA addresses
  CHECK(!nvmf_nv04_gart_set(view(gart), 1, 0x1800));
  CHECK(!nvmf_nv04_gart_header(view(gart), 17));                    // does not fit the view
  CHECK(!nvmf_nv04_gart_header(view(gart), 0));
  std::vector<uint8_t> big(8 + 4 * (kNvmfNv04GartMaxPages + 1), 0);
  CHECK(!nvmf_nv04_gart_header(view(big), kNvmfNv04GartMaxPages + 1));
  CHECK(nvmf_nv04_gart_header(view(big), kNvmfNv04GartMaxPages) && word(big, 4) == 128u * 1024 * 1024 - 1);

  // A VM-target object through the list: page frame from entry start >> 12, adjust = start & 0xfff, PCI read-write.
  std::vector<uint8_t> object(16, 0);
  CHECK(nvmf_nv04_gart_dma_object(view(object), ConstByteView(gart.data(), gart.size()), kNvmfDmaInMemory, 0x3123, 0xfff));
  CHECK(word(object, 0) == (0x03du | 0x00023000u | (0x123u << 20)) && word(object, 4) == 0xfff);
  CHECK(word(object, 8) == (0x12345000u | 2) && word(object, 12) == word(object, 8));
  CHECK(!nvmf_nv04_gart_dma_object(view(object), ConstByteView(gart.data(), gart.size()), kNvmfDmaInMemory, 0, 0xfff));      // the list
  CHECK(!nvmf_nv04_gart_dma_object(view(object), ConstByteView(gart.data(), gart.size()), kNvmfDmaInMemory, 0x2000, 0xfff)); // absent
  CHECK(!nvmf_nv04_gart_dma_object(view(object), ConstByteView(gart.data(), gart.size()), kNvmfDmaInMemory, 0xf000, 0x1000)); // past
}

void nv41_nv44_gart() {
  std::vector<uint8_t> table(64, 0);
  CHECK(nvmf_nv41_gart_set(view(table), 2, 0x7fffff000ull));        // 39-bit address: (address >> 7) | 1
  CHECK(word(table, 8) == ((0x7fffff000ull >> 7) | 1));
  CHECK(!nvmf_nv41_gart_set(view(table), 2, 1ull << 39));
  CHECK(!nvmf_nv41_gart_set(view(table), 16, 0x1000));
  CHECK(nvmf_nv41_gart_clear(view(table), 2) && word(table, 8) == 0);

  // NV44: p0 | p1 << 27, p1 >> 5 | p2 << 22, p2 >> 10 | p3 << 17, p3 >> 15 | 0x40000000.
  std::vector<uint8_t> t44(32, 0);
  CHECK(nvmf_nv44_gart_fill(view(t44), 0x10000));
  const uint32_t d = 0x10;
  CHECK(word(t44, 0) == (d | (d << 27)) && word(t44, 4) == ((d >> 5) | (d << 22)) && word(t44, 8) == ((d >> 10) | (d << 17)) &&
        word(t44, 12) == ((d >> 15) | 0x40000000u));
  const uint32_t p[4] = {0x7ffffff, 0x1234567, 0x5555555, 0x2aaaaaa};
  for (uint32_t i = 0; i < 4; ++i) CHECK(nvmf_nv44_gart_set(view(t44), 4 + i, uint64_t{p[i]} << 12));
  CHECK(word(t44, 16) == (p[0] | (p[1] << 27)) && word(t44, 20) == ((p[1] >> 5) | (p[2] << 22)) &&
        word(t44, 24) == ((p[2] >> 10) | (p[3] << 17)) && word(t44, 28) == ((p[3] >> 15) | 0x40000000u));
  for (uint32_t i = 0; i < 8; ++i) {
    uint64_t back = 0;
    CHECK(nvmf_nv44_gart_page(ConstByteView(t44.data(), t44.size()), i, &back));
    CHECK(back == (i < 4 ? 0x10000ull : uint64_t{p[i - 4]} << 12));
  }
  CHECK(nvmf_nv44_gart_set(view(t44), 5, 0x10000));                 // clearing one slot leaves its neighbours
  uint64_t back = 0;
  CHECK(nvmf_nv44_gart_page(ConstByteView(t44.data(), t44.size()), 4, &back) && back == uint64_t{p[0]} << 12);
  CHECK(nvmf_nv44_gart_page(ConstByteView(t44.data(), t44.size()), 6, &back) && back == uint64_t{p[2]} << 12);
  CHECK(!nvmf_nv44_gart_set(view(t44), 8, 0x1000));
  CHECK(!nvmf_nv44_gart_set(view(t44), 0, 1ull << 39));
  std::vector<uint8_t> odd(20, 0);
  CHECK(!nvmf_nv44_gart_fill(view(odd), 0x10000));
}

void gart_sequences() {
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x10008c, 0x1);
    CHECK(nvmf_nv41_gart_init(bar0, 0x20000));
    CHECK(bar0.wrote_exactly({{0x100800, 0x20002}, {0x10008c, 0x101}, {0x100820, 0}}));
    CHECK(!nvmf_nv41_gart_init(bar0, 0x100000000ull));
    bar0.clear_log();
    FakeDriverTime time;
    bar0.define(0x100810).self_clearing(1u << 5, 2);
    CHECK(nvmf_nv41_gart_flush(bar0, time));
    CHECK(bar0.wrote_exactly({{0x100810, 0x22}, {0x100810, 0}}));
    CHECK(time.total_delay_us() < 1000);
  }
  {
    RegisterModel bar0("bar0", kBar0);           // bit 5 never clears: the 2000 ms timeout, then the closing write
    FakeDriverTime time;
    bar0.define(0x100810).on_write([&](uint64_t v) { if (v == 0x22) bar0.poke(0x100810, 0x22); });
    CHECK(!nvmf_nv41_gart_flush(bar0, time));
    CHECK(time.total_delay_us() >= 2'000'000 && time.total_delay_us() < 2'100'000);
    CHECK(bar0.writes_to(0x100810).back() == 0);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x10020c, 0x10000000);             // 256 MiB of VRAM
    bar0.poke(0x10008c, 0x100);
    CHECK(nvmf_nv44_gart_init(bar0, 0x0ff80000, 0x8000, 128 * 1024));
    // addr = 256 MiB - (((0x0ff80000 >> 19) + 1) << 19) = 0
    CHECK(bar0.wrote_exactly({{0x100850, 0x80000000},
                              {0x100818, 0x8000},
                              {0x100804, 32 * 1024 * 4096u},
                              {0x100850, 0x00008000},
                              {0x10008c, 0x300},
                              {0x100820, 0},
                              {0x10082c, 1},
                              {0x100800, 0x10}}));
    bar0.clear_log();
    CHECK(nvmf_nv44_gart_init(bar0, 0x0f000000, 0x8000, 4));
    CHECK(bar0.writes_to(0x100800).back() == ((0x10000000u - (((0x0f000000u >> 19) + 1) << 19)) | 0x10));
    bar0.clear_log();
    CHECK(!nvmf_nv44_gart_init(bar0, 0x10000000, 0x8000, 4));   // the table above VRAM
    CHECK(!nvmf_nv44_gart_init(bar0, 0x0f040000, 0x8000, 4));   // not 512 KiB aligned
    CHECK(!nvmf_nv44_gart_init(bar0, 0x0f000000, 0x8000, 6));   // not a multiple of 4 pages
    CHECK(!nvmf_nv44_gart_init(bar0, 0x0f000000, 0x8800, 4));
    CHECK(bar0.write_count() == 0);
    bar0.set_dead(true);
    CHECK(!nvmf_nv44_gart_init(bar0, 0x0f000000, 0x8000, 4));
    bar0.set_dead(false);
    CHECK(bar0.write_count() == 0);

    FakeDriverTime time;
    bar0.define(0x100808).self_clearing(1u << 0, 1);
    CHECK(nvmf_nv44_gart_flush(bar0, time, 512 * 1024 * 1024));
    CHECK(bar0.wrote_exactly({{0x100814, 512u * 1024 * 1024 - 4096}, {0x100808, 0x20}, {0x100808, 0}}));
    CHECK(!nvmf_nv44_gart_flush(bar0, time, 0));
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(0x100808).on_write([&](uint64_t v) { if (v == 0x20) bar0.poke(0x100808, 0x21); });
    CHECK(!nvmf_nv44_gart_flush(bar0, time, 1 << 20));
    CHECK(time.total_delay_us() >= 2'000'000 && bar0.writes_to(0x100808).back() == 0);
  }
}

void nv04_dma_objects() {
  std::vector<uint8_t> o(16, 0);
  // VRAM, read-only, from memory: class | 0x3000 | 0x4000 | adjust << 20; word 2 without the writable bit.
  CHECK(nvmf_nv04_dma_object(view(o), kNvmfDmaFromMemory, Tg::Vram, Ac::ReadOnly, 0x123456, 0xffff));
  CHECK(word(o, 0) == (0x002u | 0x3000u | 0x4000u | (0x456u << 20)) && word(o, 4) == 0xffff && word(o, 8) == 0x123000 &&
        word(o, 12) == 0x123000);
  CHECK(nvmf_nv04_dma_object(view(o), kNvmfDmaToMemory, Tg::PciNonSnooped, Ac::WriteOnly, 0x1000, 0xfff));
  CHECK(word(o, 0) == (0x003u | 0x33000u | 0x8000u) && word(o, 8) == (0x1000u | 2));
  CHECK(nvmf_nv04_dma_object(view(o), kNvmfDmaInMemory, Tg::Vm, Ac::ReadOnly, 0x2000, 0xfff));   // VM: PCI read-write
  CHECK(word(o, 0) == (0x03du | 0x23000u) && word(o, 8) == (0x2000u | 2));
  CHECK(nvmf_nv04_dma_object(view(o), kNvmfDmaInMemory, Tg::Pci, Ac::ReadWrite, 0, 0xffffffffull));
  CHECK(!nvmf_nv04_dma_object(view(o), kNvmfDmaInMemory, Tg::Pci, Ac::ReadWrite, 1, 0xffffffffull));   // end past 4 GiB
  CHECK(!nvmf_nv04_dma_object(view(o), kNvmfDmaInMemory, Tg::Vram, Ac::Vm, 0, 0xfff));
  CHECK(!nvmf_nv04_dma_object(view(o), 0x1000, Tg::Vram, Ac::ReadWrite, 0, 0xfff));
  std::vector<uint8_t> small(12, 0);
  CHECK(!nvmf_nv04_dma_object(view(small), kNvmfDmaInMemory, Tg::Vram, Ac::ReadWrite, 0, 0xfff));
  CHECK(small == std::vector<uint8_t>(12, 0));
}

void nv50_dma_objects() {
  std::vector<uint8_t> o(24, 0xee);
  const NvMemFifoChip nv50 = nvmftest::chip(0x50), g84 = nvmftest::chip(0x86), gf100 = nvmftest::chip(0xc0);
  NvMemFifoDmaObject d = nvmf_dma_object_defaults(nv50, Tg::Vram, 0x12'3456'7000ull, 0x13'0000'0fffull);
  CHECK(d.priv == 1 && d.part == 1 && d.kind == 0 && d.comp == 0 && d.access == Ac::ReadWrite);
  CHECK(nvmf_nv50_dma_object(nv50, d, view(o)));
  CHECK(word(o, 0) == ((1u << 20) | 0x10000u | 0x80000u | 0x3d) && word(o, 4) == 0x00000fff && word(o, 8) == 0x34567000);
  CHECK(word(o, 12) == ((0x13u << 24) | 0x12u) && word(o, 16) == 0 && word(o, 20) == (1u << 16));
  NvMemFifoDmaObject vm = nvmf_dma_object_defaults(nv50, Tg::Vm, 0, 0xffffffffffull);
  CHECK(vm.priv == 0 && vm.part == 0 && vm.comp == 3 && vm.kind == 0x7f && vm.access == Ac::Vm);
  CHECK(nvmf_nv50_dma_object(nv50, vm, view(o)));
  CHECK(word(o, 0) == ((3u << 29) | (0x7fu << 22) | 0x3d) && word(o, 4) == 0xffffffff && word(o, 12) == (0xffu << 24) && word(o, 20) == 0);
  NvMemFifoDmaObject full = d;                   // every NV50 field
  full.target = Tg::PciNonSnooped;
  full.access = Ac::ReadOnly;
  full.priv = 2;
  full.kind = 0x70;
  full.comp = 2;
  full.part = 2;
  full.encryption = 1;
  full.comptag_base = 0x123;
  full.comptag_limit = 0xabc;
  full.comp_base = 0xbeef;
  CHECK(!nvmf_nv50_dma_object(nv50, full, view(o)));   // encryption is G84+
  CHECK(nvmf_nv50_dma_object(g84, full, view(o)));
  CHECK(word(o, 0) == ((2u << 29) | (0x70u << 22) | (2u << 20) | 0x30000u | 0x40000u | 0x3d));
  CHECK(word(o, 16) == (0x123u | (0xabcu << 16)) && word(o, 20) == (0xbeefu | (2u << 16) | (1u << 18)));
  NvMemFifoDmaObject bad = d;
  bad.kind = 0x80; CHECK(!nvmf_nv50_dma_object(nv50, bad, view(o)));
  bad = d; bad.priv = 3; CHECK(!nvmf_nv50_dma_object(nv50, bad, view(o)));
  bad = d; bad.limit = 1ull << 40; CHECK(!nvmf_nv50_dma_object(nv50, bad, view(o)));
  bad = d; bad.start = bad.limit + 1; CHECK(!nvmf_nv50_dma_object(nv50, bad, view(o)));
  bad = d; bad.access = Ac::Vm; CHECK(!nvmf_nv50_dma_object(nv50, bad, view(o)));
  bad = d; bad.comptag_base = 0x1000; CHECK(!nvmf_nv50_dma_object(nv50, bad, view(o)));

  NvMemFifoDmaObject f = nvmf_dma_object_defaults(gf100, Tg::Pci, 0x1000, 0x1fff);
  CHECK(f.part == 2 && f.priv == 1);
  CHECK(nvmf_nv50_dma_object(gf100, f, view(o)));
  CHECK(word(o, 0) == ((1u << 20) | 0x20000u | 0x80000u | 0x3d) && word(o, 20) == (2u << 16) && word(o, 16) == 0);
  NvMemFifoDmaObject fvm = nvmf_dma_object_defaults(gf100, Tg::Vm, 0, 0xfff);
  CHECK(fvm.kind == 0xff && fvm.comp == 0);
  CHECK(nvmf_nv50_dma_object(gf100, fvm, view(o)) && word(o, 0) == ((0xffu << 22) | 0x3d) && word(o, 20) == 0);   // 8-bit kind
  bad = f; bad.comp = 1; CHECK(!nvmf_nv50_dma_object(gf100, bad, view(o)));
  bad = f; bad.comp_base = 1; CHECK(!nvmf_nv50_dma_object(gf100, bad, view(o)));
  CHECK(!nvmf_nv50_dma_object(nvmftest::chip(0xd9), f, view(o)));   // GF119 objects are the display form
  CHECK(!nvmf_nv50_dma_object(nvmftest::chip(0x40), f, view(o)));
  std::vector<uint8_t> small(20, 0);
  CHECK(!nvmf_nv50_dma_object(gf100, f, view(small)));
}

void display_dma_objects() {
  std::vector<uint8_t> o(24, 0xee);
  const NvMemFifoChip gf119 = nvmftest::chip(0xd9), gp102 = nvmftest::chip(0x132), gv100 = nvmftest::chip(0x140);
  // GF119: (kind << 20) | (page << 6) | 9 for VRAM; start >> 8, limit >> 8; words 3-5 zero.
  CHECK(nvmf_display_dma_object(gf119, Tg::Vram, Ac::ReadWrite, 0x1234500, 0x12345ff + 0x100000, 0xfe, true, view(o)));
  CHECK(word(o, 0) == ((0xfeu << 20) | (1u << 6) | 9) && word(o, 4) == 0x12345 && word(o, 8) == (0x12345ff + 0x100000) >> 8);
  CHECK(word(o, 12) == 0 && word(o, 16) == 0 && word(o, 20) == 0);
  CHECK(nvmf_display_dma_object(gp102, Tg::Vm, Ac::Vm, 0, 0xffffffffffull, 0xff, false, view(o)));
  CHECK(word(o, 0) == (0xffu << 20) && word(o, 8) == 0xffffffff);
  CHECK(!nvmf_display_dma_object(gf119, Tg::Pci, Ac::ReadWrite, 0, 0xfff, 0, true, view(o)));          // no source: refused
  CHECK(!nvmf_display_dma_object(gf119, Tg::PciNonSnooped, Ac::ReadWrite, 0, 0xfff, 0, true, view(o)));
  CHECK(!nvmf_display_dma_object(gf119, Tg::Vram, Ac::ReadOnly, 0, 0xfff, 0, true, view(o)));
  CHECK(!nvmf_display_dma_object(gf119, Tg::Vram, Ac::ReadWrite, 0x80, 0xfff, 0, true, view(o)));
  CHECK(!nvmf_display_dma_object(nvmftest::chip(0xc8), Tg::Vram, Ac::ReadWrite, 0, 0xfff, 0, true, view(o)));   // before GF119

  // GV100 v03: kind bit 20, small pages 0x40, read-write 4, target 1 VRAM / 3 coherent / 2 non-coherent; 20 bytes.
  std::vector<uint8_t> v(20, 0xee);
  CHECK(nvmf_display_dma_object(gv100, Tg::Vram, Ac::ReadWrite, 0x12'3456'7800ull, 0xff'ffff'ffffull, 0xfe, true, view(v)));
  CHECK(word(v, 0) == (0x100000u | 0x40 | 4 | 1) && word(v, 4) == 0x12345678 && word(v, 8) == 0 && word(v, 12) == 0xffffffff &&
        word(v, 16) == 0);
  CHECK(nvmf_display_dma_object(gv100, Tg::Pci, Ac::ReadOnly, 1ull << 46, (1ull << 46) + 0xfff, 0, false, view(v)));
  CHECK(word(v, 0) == 3 && word(v, 4) == 0 && word(v, 8) == 0x40 && word(v, 12) == 0xf && word(v, 16) == 0x40);   // 39-bit >> 8 fields
  CHECK(nvmf_display_dma_object(nvmftest::chip(0x162), Tg::PciNonSnooped, Ac::ReadWrite, 0, 0xfff, 0, true, view(v)) && word(v, 0) == (0x40u | 4 | 2));
  CHECK(!nvmf_display_dma_object(gv100, Tg::Vm, Ac::Vm, 0, 0xfff, 0, true, view(v)));
  CHECK(!nvmf_display_dma_object(gv100, Tg::Vram, Ac::WriteOnly, 0, 0xfff, 0, true, view(v)));
  CHECK(!nvmf_display_dma_object(gv100, Tg::Vram, Ac::ReadWrite, 0, 1ull << 47, 0, true, view(v)));
  std::vector<uint8_t> small(16, 0);
  CHECK(!nvmf_display_dma_object(gv100, Tg::Vram, Ac::ReadWrite, 0, 0xfff, 0, true, view(small)));
}

void nv50_channels() {
  NvMemFifoNv50Channel c;
  CHECK(nvmf_nv50_channel_layout(nvmftest::chip(0x50), &c));
  CHECK(c.ramfc == 0 && c.ramfc_bytes == 0x200 && c.engines == 0x200 && c.page_directory == 0x1400 && c.ramht == 0x5400 &&
        c.ramht_bytes == 0x8000 && c.cache == 0x400);
  CHECK(nvmf_nv50_channel_layout(nvmftest::chip(0xa3), &c));
  CHECK(c.engines == 0 && c.page_directory == 0x200 && c.cache == 0x4400 && c.ramfc == 0x5400 && c.ramfc_bytes == 0x100 && c.ramht == 0x5500);
  CHECK(c.page_directory == nvmftest::chip(0xa3).nv50_pd_offset);
  CHECK(!nvmf_nv50_channel_layout(nvmftest::chip(0xc0), &c));
  CHECK(nvmf_nv50_engine_slot(nvmftest::chip(0x50), 1).value() == 0x200 && nvmf_nv50_engine_slot(nvmftest::chip(0x50), 2).value() == 0x260);
  CHECK(!nvmf_nv50_engine_slot(nvmftest::chip(0x50), 3).has_value());
  const uint32_t g84[7] = {0, 0x20, 0x60, 0xc0, 0x40, 0xa0, 0x80};
  for (uint32_t e = 1; e <= 6; ++e) CHECK(nvmf_nv50_engine_slot(nvmftest::chip(0x84), e).value() == g84[e]);
  CHECK(!nvmf_nv50_engine_slot(nvmftest::chip(0x84), 0).has_value() && !nvmf_nv50_engine_slot(nvmftest::chip(0x84), 7).has_value());

  std::vector<uint8_t> r(24, 0xee);
  // envytools form: word 3 = (limit >> 32) << 24 | start >> 32.
  CHECK(nvmf_nv50_engine_bind(view(r), 0x1'2000'0000ull, 0x1'0000'0000ull));
  CHECK(word(r, 0) == 0x00190000 && word(r, 4) == 0x1fffffff && word(r, 8) == 0x20000000 && word(r, 12) == ((2u << 24) | 1) &&
        word(r, 16) == 0 && word(r, 20) == 0);
  CHECK(nvmf_nv50_engine_bind(view(r), 0x10000, 0x8000) && word(r, 12) == 0 && word(r, 4) == 0x17fff);
  CHECK(!nvmf_nv50_engine_bind(view(r), 0, 0));
  CHECK(!nvmf_nv50_engine_bind(view(r), 0xff'ffff'f000ull, 0x2000));
}

void engine_unbind() {
  std::vector<uint8_t> r(24, 0xee);
  {
    RegisterModel bar0("bar0", kBar0);           // NV50: 0x00b860 bit 0 around the unload
    FakeDriverTime time;
    bar0.poke(0x00b860, 0x10);
    bar0.define(0x0032fc).on_read([](uint64_t v) { return v; });
    CHECK(nvmf_nv50_engine_unbind(nvmftest::chip(0x50), bar0, time, 1, 0x123000, view(r)));
    CHECK(bar0.wrote_exactly({{0x00b860, 0x11}, {0x0032fc, 0x123}, {0x00b860, 0x10}}));
    CHECK(r == std::vector<uint8_t>(24, 0));
  }
  {
    RegisterModel bar0("bar0", kBar0);           // G84: BIT(engine - 1) in 0x002520 [5:0]; busy (all-ones) for a while
    FakeDriverTime time;
    bar0.poke(0x002520, 0xffffff3f);
    int busy = 3;
    bar0.define(0x0032fc).on_read([&](uint64_t v) -> uint64_t { return busy-- > 0 ? 0xffffffffu : (v == 0xffffffffu ? 0x40 : v); });   // hooks store what they return
    std::fill(r.begin(), r.end(), 0xee);
    CHECK(nvmf_nv50_engine_unbind(nvmftest::chip(0x92), bar0, time, 4, 0x40000, view(r)));
    CHECK(bar0.wrote_exactly({{0x002520, 0xffffff08}, {0x0032fc, 0x40}, {0x002520, 0xffffff3f}}));
    CHECK(r == std::vector<uint8_t>(24, 0));
  }
  {
    RegisterModel bar0("bar0", kBar0);           // never finishes: 2000 ms, restored and zeroed all the same, reported
    FakeDriverTime time;
    bar0.define(0x0032fc).on_read([](uint64_t) -> uint64_t { return 0xffffffffu; });
    std::fill(r.begin(), r.end(), 0xee);
    CHECK(!nvmf_nv50_engine_unbind(nvmftest::chip(0x84), bar0, time, 1, 0x1000, view(r)));
    CHECK(time.total_delay_us() >= 2'000'000);
    CHECK(bar0.writes_to(0x002520).back() == 0);
    CHECK(r == std::vector<uint8_t>(24, 0));
  }
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  CHECK(!nvmf_nv50_engine_unbind(nvmftest::chip(0x84), bar0, time, 7, 0x1000, view(r)));
  CHECK(!nvmf_nv50_engine_unbind(nvmftest::chip(0x84), bar0, time, 1, 0x1800, view(r)));
  CHECK(!nvmf_nv50_engine_unbind(nvmftest::chip(0xc0), bar0, time, 1, 0x1000, view(r)));
  std::vector<uint8_t> small(20, 0);
  CHECK(!nvmf_nv50_engine_unbind(nvmftest::chip(0x84), bar0, time, 1, 0x1000, view(small)));
  CHECK(bar0.write_count() == 0);
}

// ---- RAMHT (9.8) ----

uint32_t reference_hash(uint32_t bits, uint32_t channel, uint32_t handle) {
  uint32_t h = 0;
  for (uint32_t x = handle; x != 0; x >>= bits) h ^= x & ((1u << bits) - 1);
  return (h ^ (channel << (bits - 4))) & ((1u << bits) - 1);
}

void ramht() {
  std::vector<uint8_t> table(0x8000, 0xee);
  NvMemFifoRamht h;
  CHECK(h.insert(0, 1, 1, 0x100) == NvMemFifoRamhtStatus::NotInitialized);
  CHECK(h.initialize(nvmftest::chip(0x10), view(table)));
  CHECK(h.bits() == 12 && h.entries() == 4096 && h.search_entries() == 16);
  CHECK(table == std::vector<uint8_t>(0x8000, 0));
  CHECK(h.hash(3, 0xbeef0001) == reference_hash(12, 3, 0xbeef0001));
  CHECK(h.hash(0, 0x00000123) == 0x123 && h.hash(1, 0x123) == (0x123 ^ 0x100));
  CHECK(h.hash(0, 0x00001001) == (0x001 ^ 0x1));   // pieces of 12 bits
  // Context words: NV04-NV3x 0x80000000 | ch << 24 | engine << 16 | instance >> 4.
  CHECK(h.context(5, 1, 0x18a40).value() == (0x80000000u | (5u << 24) | (1u << 16) | 0x18a4));
  CHECK(!h.context(32, 1, 0x1000).has_value() && !h.context(0, 1, 0x1008).has_value() && !h.context(0, 1, 0x100000).has_value());
  CHECK(h.nv04_config(0x10000).value() == ((3u << 24) | (3u << 16) | 0x100));
  CHECK(!h.nv04_config(0x10800).has_value() && !h.nv04_config(0x20000).has_value());

  CHECK(h.insert(5, 0xcafe, 1, 0x18a40) == NvMemFifoRamhtStatus::Ok);
  const uint32_t slot = h.hash(5, 0xcafe);
  CHECK(word(table, slot * 8) == 0xcafe && word(table, slot * 8 + 4) == (0x80000000u | (5u << 24) | (1u << 16) | 0x18a4));
  CHECK(h.lookup(5, 0xcafe).has_value() && !h.lookup(6, 0xcafe).has_value());
  CHECK(h.insert(5, 0xcafe, 1, 0x18a40) == NvMemFifoRamhtStatus::Exists);
  CHECK(h.insert(5, 0xbabe, 0, {}) == NvMemFifoRamhtStatus::Ok);   // software object: placeholder instance 0x40
  CHECK(h.lookup(5, 0xbabe).value() == (0x80000000u | (5u << 24) | 0x4));

  // Collisions: 16 handles with the same hash fill the search window; the 17th does not fit.
  uint32_t first = h.hash(2, 0x1000);
  std::vector<uint32_t> colliding;
  for (uint32_t handle = 1; colliding.size() < 17; ++handle) {
    if (h.hash(2, handle << 12 | 0) == first) colliding.push_back(handle << 12);
  }
  for (uint32_t i = 0; i < 16; ++i) CHECK(h.insert(2, colliding[i], 1, 0x20000 + 16 * i) == NvMemFifoRamhtStatus::Ok);
  for (uint32_t i = 0; i < 16; ++i) CHECK(word(table, ((first + i) & 4095) * 8) == colliding[i]);   // linear probing
  CHECK(h.insert(2, colliding[16], 1, 0x30000) == NvMemFifoRamhtStatus::Full);
  CHECK(h.remove(2, colliding[3]));
  CHECK(word(table, ((first + 3) & 4095) * 8) == 0 && word(table, ((first + 3) & 4095) * 8 + 4) == 0);
  CHECK(h.lookup(2, colliding[15]).value() == (0x80000000u | (2u << 24) | (1u << 16) | ((0x20000 + 16 * 15) >> 4)));   // past the hole
  CHECK(h.insert(2, colliding[16], 1, 0x30000) == NvMemFifoRamhtStatus::Ok);
  CHECK(word(table, ((first + 3) & 4095) * 8) == colliding[16]);
  CHECK(!h.remove(2, colliding[3]));
  CHECK(h.count() == 2 + 16);

  // NV40: channel << 23 | engine << 20 | instance >> 4.
  NvMemFifoRamht h40;
  std::vector<uint8_t> t40(0x1000, 0);
  CHECK(h40.initialize(nvmftest::chip(0x40), view(t40)) && h40.bits() == 9);
  CHECK(h40.context(31, 2, 0xffff0).value() == ((31u << 23) | (2u << 20) | 0xffff));
  CHECK(!h40.context(0, 8, 0).has_value());
  CHECK(h40.hash(31, 0x1ff) == ((0x1ff ^ (31u << 5)) & 0x1ff));   // channels above 15 fold into the table (status file)
  CHECK(h40.insert(31, 0x1ff, 1, 0x40000) == NvMemFifoRamhtStatus::Ok && h40.lookup(31, 0x1ff).has_value());
  CHECK(h40.nv04_config(0x10000).value() == ((3u << 24) | 0x100));

  // NV50 family: per-channel tables hashed with channel 0, searched in full; engine << 20 | offset >> 4.
  NvMemFifoRamht h50;
  std::vector<uint8_t> t50(0x8000, 0);
  CHECK(h50.initialize(nvmftest::chip(0x84), view(t50)) && h50.search_entries() == 4096);
  CHECK(h50.hash(7, 0x123) == 0x123);
  CHECK(h50.context(7, 1, 0x5500).value() == ((1u << 20) | 0x550));
  CHECK(!h50.nv04_config(0x10000).has_value());
  for (uint32_t i = 0; i < 100; ++i) CHECK(h50.insert(0, 0x1000 * (i + 1), 1, 0x10 * i) == NvMemFifoRamhtStatus::Ok);
  CHECK(h50.lookup(0, 0x1000 * 100).value() == ((1u << 20) | 99));
  CHECK(h50.lookup(9, 0x1000 * 100).has_value());   // the channel does not take part
  std::vector<uint8_t> wrong(0x3000, 0);
  CHECK(!h50.initialize(nvmftest::chip(0x84), view(wrong)));
  CHECK(!h50.initialize(nvmftest::chip(0xc0), view(t50)));
  CHECK(h50.insert(0, 1, 1, 0) == NvMemFifoRamhtStatus::NotInitialized);
}

}  // namespace

int main() {
  pramin();
  nv04_gart();
  nv41_nv44_gart();
  gart_sequences();
  nv04_dma_objects();
  nv50_dma_objects();
  display_dma_objects();
  nv50_channels();
  engine_unbind();
  ramht();
  return nvmftest::report("NvMemFifoObjectsTest");
}
