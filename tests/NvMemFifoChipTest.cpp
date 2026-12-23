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

// The chip description of the NvMemFifo unit against table 1.1 and sections 1.2, 4.1, 5.8, 5.11, 7.2 and 16 of
// docs/Hardware/Nvidia/MemoryAndFifo.md: every row of the table, the integrated parts, channel id ranges, the instance BAR index and the
// doorbell tokens.
#include <initializer_list>
#include "FakeNvMemFifoCheck.hpp"

using namespace hardware::nv_memfifo;
using G = NvMemFifoGeneration;

namespace {

void table_rows() {
  struct Row {
    uint16_t chipset;
    G generation;
    uint32_t channel_class;
    uint32_t channels;
    NvMemFifoMmuFormat mmu;
    uint8_t va_bits;
  };
  static const Row rows[] = {
      {0x04, G::Nv04, 0x006b, 16, NvMemFifoMmuFormat::None, 32},     {0x05, G::Nv04, 0x006b, 16, NvMemFifoMmuFormat::None, 32},
      {0x10, G::Nv10, 0x006e, 32, NvMemFifoMmuFormat::None, 32},     {0x1a, G::Nv10, 0x006e, 32, NvMemFifoMmuFormat::None, 32},
      {0x17, G::Nv17, 0x176e, 32, NvMemFifoMmuFormat::None, 32},     {0x1f, G::Nv17, 0x176e, 32, NvMemFifoMmuFormat::None, 32},
      {0x25, G::Nv17, 0x176e, 32, NvMemFifoMmuFormat::None, 32},     {0x34, G::Nv17, 0x176e, 32, NvMemFifoMmuFormat::None, 32},
      {0x40, G::Nv40, 0x406e, 32, NvMemFifoMmuFormat::None, 32},     {0x4e, G::Nv40, 0x406e, 32, NvMemFifoMmuFormat::None, 32},
      {0x67, G::Nv40, 0x406e, 32, NvMemFifoMmuFormat::None, 32},     {0x50, G::Nv50, 0x506f, 128, NvMemFifoMmuFormat::Nv50, 40},
      {0x84, G::G84, 0x826f, 128, NvMemFifoMmuFormat::Nv50, 40},     {0x98, G::G84, 0x826f, 128, NvMemFifoMmuFormat::Nv50, 40},
      {0xac, G::G84, 0x826f, 128, NvMemFifoMmuFormat::Nv50, 40},     {0xa3, G::G84, 0x866f, 128, NvMemFifoMmuFormat::Nv50, 40},
      {0xaf, G::G84, 0x866f, 128, NvMemFifoMmuFormat::Nv50, 40},     {0xc0, G::Fermi, 0x906f, 128, NvMemFifoMmuFormat::Gf100, 40},
      {0xd9, G::Fermi, 0x906f, 128, NvMemFifoMmuFormat::Gf100, 40},  {0xe4, G::Kepler, 0xa06f, 4096, NvMemFifoMmuFormat::Gf100, 40},
      {0xf0, G::Kepler, 0xa16f, 4096, NvMemFifoMmuFormat::Gf100, 40}, {0x106, G::Kepler, 0xa06f, 1024, NvMemFifoMmuFormat::Gf100, 40},
      {0xea, G::Kepler, 0xa06f, 128, NvMemFifoMmuFormat::Gf100, 40}, {0x117, G::Maxwell, 0xa16f, 2048, NvMemFifoMmuFormat::Gf100, 40},
      {0x124, G::Maxwell, 0xb06f, 0, NvMemFifoMmuFormat::Gf100, 40}, {0x12b, G::Maxwell, 0xb06f, 0, NvMemFifoMmuFormat::Gf100, 40},
      {0x134, G::Pascal, 0xc06f, 0, NvMemFifoMmuFormat::Ver2, 49},   {0x140, G::Volta, 0xc36f, 0, NvMemFifoMmuFormat::Ver2, 49},
      {0x164, G::Turing, 0xc46f, 0, NvMemFifoMmuFormat::Ver2, 49},   {0x172, G::Ampere, 0xc56f, 0, NvMemFifoMmuFormat::Ver2, 49},
      {0x194, G::Ampere, 0xc56f, 0, NvMemFifoMmuFormat::Ver2, 49},   {0x180, G::Hopper, 0xc86f, 0, NvMemFifoMmuFormat::Ver3, 57},
      {0x1a0, G::Blackwell, 0xc96f, 0, NvMemFifoMmuFormat::Ver3, 57}, {0x1b2, G::Blackwell, 0xca6f, 0, NvMemFifoMmuFormat::Ver3, 57},
  };
  for (const Row& row : rows) {
    NvMemFifoChip c;
    CHECK(nvmf_describe_chip(row.chipset, &c));
    if (c.generation != row.generation || c.channel_class != row.channel_class || c.channels != row.channels || c.mmu != row.mmu ||
        c.va_bits != row.va_bits) {
      printf("  chipset 0x%x: generation %s class 0x%x channels %u\n", row.chipset, nvmf_generation_name(c.generation), c.channel_class,
             c.channels);
      CHECK(false);
    }
    CHECK(c.gpfifo == (row.generation >= G::Nv50));
  }
}

void unknown_chips() {
  static const uint16_t unknown[] = {0x00, 0x01, 0x03, 0x06, 0x12, 0x16, 0x19, 0x4f, 0x51, 0x60, 0x83, 0xb0, 0xda, 0xdf, 0xf2, 0x105,
                                     0x109, 0x116, 0x12c, 0x13c, 0x141, 0x15b, 0x161, 0x169, 0x1c0, 0xffff};
  for (const uint16_t chipset : unknown) {
    NvMemFifoChip c;
    c.generation = G::Kepler;          // must be reset
    CHECK(!nvmf_describe_chip(chipset, &c));
    CHECK(!c.known());
    CHECK(!c.channel_usable(0));
  }
}

void channel_ranges() {
  // NV04: 16 channels, 15 is the marker; NV10+: 31 the marker.
  NvMemFifoChip c = nvmftest::chip(0x04);
  CHECK(c.channel_usable(0) && c.channel_usable(14) && !c.channel_usable(15));
  c = nvmftest::chip(0x40);
  CHECK(c.channel_usable(0) && c.channel_usable(30) && !c.channel_usable(31));
  // NV50-GT21x: 1..126.
  c = nvmftest::chip(0x50);
  CHECK(!c.channel_usable(0) && c.channel_usable(1) && c.channel_usable(126) && !c.channel_usable(127));
  c = nvmftest::chip(0xa8);
  CHECK(!c.channel_usable(0) && c.channel_usable(126) && !c.channel_usable(127));
  // GF100+: every id.
  c = nvmftest::chip(0xc0);
  CHECK(c.channel_usable(0) && c.channel_usable(127) && !c.channel_usable(128));
  c = nvmftest::chip(0xe4);
  CHECK(c.channel_usable(4095) && !c.channel_usable(4096));
}

void structure_sizes() {
  CHECK(nvmftest::chip(0x04).ramfc_bytes == 32);
  CHECK(nvmftest::chip(0x11).ramfc_bytes == 32);
  CHECK(nvmftest::chip(0x30).ramfc_bytes == 64);
  CHECK(nvmftest::chip(0x47).ramfc_bytes == 128);
  CHECK(nvmftest::chip(0x50).instance_block_bytes == 0x10000 && nvmftest::chip(0x50).nv50_pd_offset == 0x1400);
  CHECK(nvmftest::chip(0x86).instance_block_bytes == 0x10000 && nvmftest::chip(0x86).nv50_pd_offset == 0x200);
  CHECK(nvmftest::chip(0xc4).instance_block_bytes == 0x1000);
  CHECK(nvmftest::chip(0x50).runlist_entry_bytes == 4);
  CHECK(nvmftest::chip(0xc0).runlist_entry_bytes == 8 && nvmftest::chip(0x13b).runlist_entry_bytes == 8);
  CHECK(nvmftest::chip(0x140).runlist_entry_bytes == 16 && nvmftest::chip(0x1b0).runlist_entry_bytes == 16);
  CHECK(nvmftest::chip(0x50).pbdma_stride == 0 && nvmftest::chip(0xc0).pbdma_stride == 0x2000);
  CHECK(nvmftest::chip(0x168).pbdma_stride == 0x2000 && nvmftest::chip(0x170).pbdma_stride == 0x800);
  CHECK(!nvmftest::chip(0xe4).tsg && nvmftest::chip(0xf1).tsg && nvmftest::chip(0x117).tsg);
  CHECK(!nvmftest::chip(0x118).big_page_per_instance && nvmftest::chip(0x120).big_page_per_instance && nvmftest::chip(0x120).sparse);
  CHECK(!nvmftest::chip(0x13b).subcontexts && nvmftest::chip(0x140).subcontexts && nvmftest::chip(0x140).fault_buffers);
  CHECK(nvmftest::chip(0x130).replayable_faults && !nvmftest::chip(0x12b).replayable_faults);
  CHECK(!nvmftest::chip(0x140).gsp_optional && nvmftest::chip(0x162).gsp_optional && nvmftest::chip(0x197).gsp_optional);
  CHECK(nvmftest::chip(0x180).gsp_only && nvmftest::chip(0x1b0).gsp_only && !nvmftest::chip(0x197).gsp_only);
  CHECK(nvmftest::chip(0x170).per_runlist_blocks && !nvmftest::chip(0x168).per_runlist_blocks);
}

void integrated_parts() {
  NvMemFifoChip c = nvmftest::chip(0x1a);
  CHECK(c.integrated && c.stolen_memory && c.host_bridge_vram);
  c = nvmftest::chip(0x1f);
  CHECK(c.host_bridge_vram);
  for (const uint16_t igp : {0x4c, 0x4e, 0x63, 0x67, 0x68}) {
    c = nvmftest::chip(igp);
    CHECK(c.integrated && c.stolen_memory && !c.host_bridge_vram && c.nv44_class);
  }
  for (const uint16_t nv44 : {0x44, 0x46, 0x4a}) CHECK(nvmftest::chip(nv44).nv44_class && !nvmftest::chip(nv44).integrated);
  for (const uint16_t other : {0x40, 0x41, 0x42, 0x43, 0x45, 0x47, 0x49, 0x4b}) CHECK(!nvmftest::chip(other).nv44_class);
  for (const uint16_t mcp : {0xaa, 0xac, 0xaf}) CHECK(nvmftest::chip(mcp).stolen_memory && !nvmftest::chip(mcp).tegra);
  c = nvmftest::chip(0xea);
  CHECK(c.tegra && c.system_noncoherent_aperture == 3 && !c.has_bar2());
  c = nvmftest::chip(0x12b);
  CHECK(c.tegra && c.system_noncoherent_aperture == 0 && !c.has_bar2());
  c = nvmftest::chip(0x13b);
  CHECK(c.tegra && c.system_noncoherent_aperture == 0 && !c.has_bar2());
  CHECK(nvmftest::chip(0x134).system_noncoherent_aperture == 3 && nvmftest::chip(0x134).has_bar2());
}

void instance_bar() {
  CHECK(!nvmf_instance_bar_resource(nvmftest::chip(0x30), false, false).has_value());
  CHECK(!nvmf_instance_bar_resource(nvmftest::chip(0x12b), false, true).has_value());
  // NV40: resource 2, or 3 when BAR0/BAR1 are 64-bit.
  Optional<uint8_t> r = nvmf_instance_bar_resource(nvmftest::chip(0x40), false, false);
  CHECK(r.has_value() && *r == 2);
  r = nvmf_instance_bar_resource(nvmftest::chip(0x40), false, true);
  CHECK(r.has_value() && *r == 3);
  // TU104: BAR0 32-bit, BAR1 64-bit: the instance BAR is resource 3 (config 0x1c/0x20).
  r = nvmf_instance_bar_resource(nvmftest::chip(0x164), false, true);
  CHECK(r.has_value() && *r == 3);
  // GA100 may read BAR0 back as 64-bit.
  r = nvmf_instance_bar_resource(nvmftest::chip(0x170), true, true);
  CHECK(r.has_value() && *r == 4);
}

void doorbells() {
  CHECK(nvmftest::chip(0x140).usermode_base == 0x810000);
  CHECK(nvmftest::chip(0x162).usermode_base == 0xbb0000 && nvmftest::chip(0x172).usermode_base == 0xbb0000);
  CHECK(nvmftest::chip(0x180).usermode_base == 0);
  CHECK(!nvmf_doorbell_token(nvmftest::chip(0x13b), 0, 1).has_value());
  CHECK(!nvmf_doorbell_token(nvmftest::chip(0x140), 0, 1).has_value());      // GV100: no token form in the document
  Optional<uint32_t> t = nvmf_doorbell_token(nvmftest::chip(0x164), 3, 0x12);
  CHECK(t.has_value() && *t == 0x00030012);
  CHECK(!nvmf_doorbell_token(nvmftest::chip(0x164), 0x80, 1).has_value());
  CHECK(!nvmf_doorbell_token(nvmftest::chip(0x164), 1, 0x1000).has_value());
  t = nvmf_doorbell_token(nvmftest::chip(0x172), 0x1234, 0x7ff);
  CHECK(t.has_value() && *t == 0x123407ff);
  t = nvmf_doorbell_token(nvmftest::chip(0x1b0), 5, 9);
  CHECK(t.has_value() && *t == 0x40050009);
  CHECK(!nvmf_doorbell_token(nvmftest::chip(0x1b0), 0x4000, 9).has_value());
  t = nvmf_doorbell_token(nvmftest::chip(0x1a0), 5, 9);
  CHECK(t.has_value() && *t == 0x00050009);
}

}  // namespace

int main() {
  table_rows();
  unknown_chips();
  channel_ranges();
  structure_sizes();
  integrated_parts();
  instance_bar();
  doorbells();
  return nvmftest::report("NvMemFifoChipTest");
}
