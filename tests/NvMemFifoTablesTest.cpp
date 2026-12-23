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

// The generated tables of the NvMemFifo unit (generate_tables.py from docs/Hardware/Nvidia/MemoryAndFifo.Tables.md and
// MemoryAndFifo.HostClasses.md) and the field and little-endian helpers of NvMemFifoBits.hpp: spot values read off the document, and
// the invariants each table must keep.
#include <string.h>
#include "FakeNvMemFifoCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoKinds.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFaultNames.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmuVer3.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoHostClasses.hpp"

using namespace hardware::nv_memfifo;
using namespace hardware::nv_memfifo::ver3;

namespace {

void kind_tables() {
  // NV50: kind 0 is plain, not swizzled; 0x01 is not a valid kind; 0x18 swizzled; 0x7f invalid.
  CHECK(kinds::kNv50[0x00] == 1 && kinds::kNv50[0x01] == kinds::kNv50Invalid && kinds::kNv50[0x18] == 2 && kinds::kNv50[0x7f] == kinds::kNv50Invalid);
  for (const uint8_t v : kinds::kNv50) CHECK(v == 1 || v == 2 || v == kinds::kNv50Invalid);
  // GF100 and later: an uncompressed kind falls back to itself, and every fallback is itself an uncompressed valid kind.
  auto check_fallbacks = [](const uint8_t* table, uint32_t size, uint8_t invalid) {
    for (uint32_t k = 0; k < size; ++k) {
      const uint8_t f = table[k];
      if (f == invalid) continue;
      CHECK(f < size && table[f] == f);
    }
  };
  check_fallbacks(kinds::kGf100, 256, kinds::kGf100Invalid);
  check_fallbacks(kinds::kGm200, 256, kinds::kGm200Invalid);
  check_fallbacks(kinds::kTu102, 16, kinds::kTu102Invalid);
  CHECK(kinds::kGf100[0x00] == 0x00 && kinds::kGf100[0xfe] == 0xfe && kinds::kGf100[0xff] == kinds::kGf100Invalid);
  CHECK(kinds::kGf100[0x11] == 0x11 && kinds::kGf100[0x17] == 0x11);
  CHECK(kinds::kTu102[0x0a] == 0x02 && kinds::kTu102[0x0f] == kinds::kTu102Invalid);
}

void name_tables() {
  CHECK(strcmp(names::kGk104RunqIntr0Names.name(0x00000020), "MEMFLUSH") == 0);
  CHECK(names::kGk104RunqIntr0Names.bitfield && !names::kVmClient.bitfield);
  CHECK(strcmp(names::kVmClient.name(0xfffffff0u), "UNKNOWN") == 0);
  CHECK(names::kGk104RunqIntr0Names.unnamed_bits(0x00000021u) == 0);
  // Every table: every name non-empty and found again by its value; a bitfield table names single bits. A value may be listed twice
  // where the engine had two names on different chips (vm_engine 0x08 is PMSPPP and PMPEG): the first name is the one reported.
  CHECK(strcmp(names::kVmEngine.name(0x08), "PMSPPP") == 0);
  const NvMemFifoNameTable* tables[] = {&names::kVmClient, &names::kVmEngine, &names::kVmFault, &names::kGf100RunqIntr0Names,
                                        &names::kGf100FifoMmuFaultEngine, &names::kGf100FifoMmuFaultReason, &names::kGk104RunqIntr1Names,
                                        &names::kGk104RunqIntr0Names, &names::kGk104FifoMmuFaultEngine, &names::kGk104FifoMmuFaultReason,
                                        &names::kGk104FifoMmuFaultHubclient, &names::kGv100FifoMmuFaultReason, &names::kTu102FifoMmuFaultEngine};
  for (const NvMemFifoNameTable* t : tables) {
    CHECK(t->count > 0);
    for (uint32_t i = 0; i < t->count; ++i) {
      CHECK(t->entries[i].name && t->entries[i].name[0] != 0);
      CHECK(t->find(t->entries[i].value) != nullptr && t->find(t->entries[i].value)->value == t->entries[i].value);
      if (t->bitfield) CHECK(__builtin_popcount(t->entries[i].value) == 1);
    }
  }
}

void ver3_fields() {
  CHECK(NV_MMU_VER3_PTE_ADDRESS.low == 12 && NV_MMU_VER3_PTE_ADDRESS.bits == 40);
  CHECK(NV_MMU_VER3_PTE_KIND.place(0xf) == 0xf00);
  CHECK(NV_MMU_VER3_PTE_ADDRESS.take(NV_MMU_VER3_PTE_ADDRESS.place(0x123456789aull)) == 0x123456789aull);
  CHECK(!NV_MMU_VER3_PTE_KIND.fits(0x10));
  // 128-bit dual PDE: the small address lives in the upper word.
  uint64_t lo = 0, hi = 0;
  CHECK(NV_MMU_VER3_DUAL_PDE_ADDRESS_SMALL.in_high() && !NV_MMU_VER3_DUAL_PDE_ADDRESS_SMALL.straddles());
  NV_MMU_VER3_DUAL_PDE_ADDRESS_SMALL.place128(lo, hi, 0xabcdef);
  CHECK(lo == 0 && hi == (uint64_t{0xabcdef} << 12));
  CHECK(NV_MMU_VER3_DUAL_PDE_ADDRESS_SMALL.take128(lo, hi) == 0xabcdef);
}

void host_classes() {
  CHECK(sizeof(host::kChannelClasses) / sizeof(host::kChannelClasses[0]) == 16);
  for (size_t i = 1; i < sizeof(host::kChannelClasses) / sizeof(host::kChannelClasses[0]); ++i) {
    CHECK(host::kChannelClasses[i] > host::kChannelClasses[i - 1]);
  }
  CHECK(host::NV906F_USERD_BYTES == 0x1000 && host::NVC36F_USERD_BYTES == 0x200 && host::NVA06F_USERD_BYTES == 0x200);
  // Every class the chip table names is a class the host-class companion describes (or a pre-GPFIFO DMA class).
  for (uint32_t chipset = 0; chipset < 0x200; ++chipset) {
    NvMemFifoChip c;
    if (!nvmf_describe_chip(static_cast<uint16_t>(chipset), &c) || !c.gpfifo) continue;
    bool found = false;
    for (const uint32_t cls : host::kChannelClasses) found |= cls == c.channel_class;
    if (!found) printf("  chipset 0x%x: class 0x%x\n", chipset, c.channel_class);
    CHECK(found);
  }
}

void little_endian_helpers() {
  uint8_t bytes[16] = {};
  ByteView view(bytes, sizeof(bytes));
  CHECK(nvmf_store32(view, 4, 0x11223344) && bytes[4] == 0x44 && bytes[7] == 0x11);
  uint32_t v32 = 0;
  CHECK(nvmf_load32(ConstByteView(bytes, sizeof(bytes)), 4, &v32) && v32 == 0x11223344);
  CHECK(nvmf_store64(view, 8, 0x0102030405060708ull) && bytes[8] == 0x08 && bytes[15] == 0x01);
  uint64_t v64 = 0;
  CHECK(nvmf_load64(ConstByteView(bytes, sizeof(bytes)), 8, &v64) && v64 == 0x0102030405060708ull);
  CHECK(!nvmf_store32(view, 14, 1) && !nvmf_store32(view, 2, 1) && !nvmf_store64(view, 12, 1) && !nvmf_store64(view, 16, 1));
  CHECK(!nvmf_load32(ConstByteView(bytes, sizeof(bytes)), 16, &v32) && !nvmf_load64(ConstByteView(bytes, sizeof(bytes)), 4, &v64));
  CHECK(!nvmf_store32(view, 0xfffffffffffffffcull, 1));
}

}  // namespace

int main() {
  kind_tables();
  name_tables();
  ver3_fields();
  host_classes();
  little_endian_helpers();
  return nvmftest::report("NvMemFifoTablesTest");
}
