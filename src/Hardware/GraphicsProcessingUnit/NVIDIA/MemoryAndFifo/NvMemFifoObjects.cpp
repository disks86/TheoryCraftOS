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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;
using Tg = NvMemFifoDmaTarget;
using Ac = NvMemFifoDmaAccess;

constexpr uint64_t kPollTimeoutUs = 2'000'000;   // the 2000 ms polls of 9.3 and 9.4
constexpr uint64_t kPollIntervalUs = 10;
constexpr uint64_t k40Bits = uint64_t{1} << 40;

// Registers of 9.3 and 9.4.
constexpr uint32_t kGartNv41Table = 0x100800;
constexpr uint32_t kGartNv44Size = 0x100804;
constexpr uint32_t kGartNv44Flush = 0x100808;
constexpr uint32_t kGartNv41Flush = 0x100810;
constexpr uint32_t kGartNv44FlushLimit = 0x100814;
constexpr uint32_t kGartNv44Dummy = 0x100818;
constexpr uint32_t kGartState = 0x100820;
constexpr uint32_t kGartNv44Unnamed82c = 0x10082c;
constexpr uint32_t kGartNv44Unnamed850 = 0x100850;
constexpr uint32_t kPbusPcie = 0x10008c;
constexpr uint32_t kPfbCstatus = 0x10020c;
constexpr uint32_t kNv50Unload = 0x00b860;
constexpr uint32_t kG84Unload = 0x002520;
constexpr uint32_t kContextUnload = 0x0032fc;

// Writes `words` at the start of `object` (all or nothing).
template <uint32_t N>
bool store_words(ByteView object, const uint32_t (&words)[N]) {
  if (object.size() < 4 * N) [[unlikely]] return false;
  for (uint32_t i = 0; i < N; ++i) {
    if (!nvmf_store32(object, 4 * i, words[i])) [[unlikely]] return false;
  }
  return true;
}

// NV44: the four 27-bit page numbers of a 16-byte group.
bool nv44_group(ConstByteView table, uint32_t group, uint32_t (&p)[4]) {
  uint32_t w[4];
  for (uint32_t i = 0; i < 4; ++i) {
    if (!nvmf_load32(table, uint64_t{group} * 16 + 4 * i, &w[i])) [[unlikely]] return false;
  }
  p[0] = w[0] & 0x7ffffff;
  p[1] = ((w[0] >> 27) | (w[1] << 5)) & 0x7ffffff;
  p[2] = ((w[1] >> 22) | (w[2] << 10)) & 0x7ffffff;
  p[3] = ((w[2] >> 17) | (w[3] << 15)) & 0x7ffffff;
  return true;
}

bool nv44_store_group(ByteView table, uint32_t group, const uint32_t (&p)[4]) {
  const uint32_t w[4] = {p[0] | (p[1] << 27), (p[1] >> 5) | (p[2] << 22), (p[2] >> 10) | (p[3] << 17), (p[3] >> 15) | 0x40000000u};
  if (uint64_t{group} * 16 + 16 > table.size()) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) {
    if (!nvmf_store32(table, uint64_t{group} * 16 + 4 * i, w[i])) [[unlikely]] return false;
  }
  return true;
}

bool page_number_27(uint64_t physical, uint32_t* page) {
  if ((physical & (kNvmfGartPage - 1)) != 0 || physical >= (uint64_t{1} << 39)) [[unlikely]] return false;
  *page = static_cast<uint32_t>(physical >> 12);
  return true;
}

bool pre_nv50(const NvMemFifoChip& chip) { return chip.known() && !chip.at_least(G::Nv50); }
bool nv50_family(const NvMemFifoChip& chip) { return chip.generation == G::Nv50 || chip.generation == G::G84; }

}  // namespace

bool nvmf_pramin_layout(const NvMemFifoChip& chip, uint32_t pbus_units, NvMemFifoPraminLayout* out) {
  NvMemFifoPraminLayout l;
  *out = l;
  if (!pre_nv50(chip)) [[unlikely]] return false;
  l.vbios_offset = 0;
  l.vbios_bytes = 0x10000;
  l.ramht_offset = 0x10000;
  l.ramht_bytes = 0x8000;
  if (chip.generation != G::Nv40) {
    l.ramfc_offset = 0x18000;
    l.ramfc_bytes = 0x800;
    l.ramro_offset = 0x18800;
    l.ramro_bytes = 0x200;
    l.objects_offset = 0x18a00;
    l.reserved_bytes = 0x80000;
    *out = l;
    return true;
  }
  l.ramro_offset = 0x18000;
  l.ramro_bytes = 0x200;
  l.ramfc_offset = 0x20000;
  l.ramfc_bytes = 0x20000;
  l.objects_offset = 0x40000;
  l.vertex_units = static_cast<uint32_t>(__builtin_popcount((pbus_units >> 8) & 0xff));
  const uint16_t c = chip.chipset;
  uint32_t per_vs = 0x4a40;
  if (c == 0x40) per_vs = 0x6aa0;
  else if (c == 0x41 || c == 0x42) per_vs = 0x4f00;
  else if (chip.nv44_class) per_vs = 0x4980;
  // (per-VS size x VS + 16 KiB) x 32 channels + 512 KiB GART + 512 KiB objects, rounded up to 4 KiB. At most ~1.7 MiB + 1 MiB.
  const uint32_t reserved = (per_vs * l.vertex_units + 16 * 1024) * 32 + 512 * 1024 + 512 * 1024;
  l.reserved_bytes = (reserved + 0xfff) & ~0xfffu;
  *out = l;
  return true;
}

// ---- GART ----

bool nvmf_nv04_gart_header(ByteView object, uint32_t pages) {
  if (pages == 0 || pages > kNvmfNv04GartMaxPages || object.size() < 8 + uint64_t{4} * pages) [[unlikely]] return false;
  const uint32_t words[2] = {kNvmfNv04GartWord0, pages * 4096u - 1};
  return store_words(object, words);
}

bool nvmf_nv04_gart_set(ByteView object, uint32_t index, uint64_t physical) {
  uint32_t limit = 0;
  if (!nvmf_load32(object, 4, &limit)) [[unlikely]] return false;
  const uint32_t pages = (limit + 1) / 4096;
  if (index >= pages || (physical & (kNvmfGartPage - 1)) != 0 || physical >= (uint64_t{1} << 32)) [[unlikely]] return false;
  return nvmf_store32(object, 8 + uint64_t{4} * index, static_cast<uint32_t>(physical) | 3);
}

bool nvmf_nv41_gart_set(ByteView table, uint32_t index, uint64_t physical) {
  if ((physical & (kNvmfGartPage - 1)) != 0 || physical >= (uint64_t{1} << 39)) [[unlikely]] return false;
  return nvmf_store32(table, uint64_t{4} * index, static_cast<uint32_t>(physical >> 7) | 1);
}

bool nvmf_nv41_gart_clear(ByteView table, uint32_t index) { return nvmf_store32(table, uint64_t{4} * index, 0); }

bool nvmf_nv44_gart_set(ByteView table, uint32_t index, uint64_t physical) {
  uint32_t page = 0;
  uint32_t p[4];
  if (!page_number_27(physical, &page) || !nv44_group(table, index / 4, p)) [[unlikely]] return false;
  p[index % 4] = page;
  return nv44_store_group(table, index / 4, p);
}

bool nvmf_nv44_gart_page(ConstByteView table, uint32_t index, uint64_t* physical) {
  uint32_t p[4];
  if (!nv44_group(table, index / 4, p)) [[unlikely]] return false;
  *physical = uint64_t{p[index % 4]} << 12;
  return true;
}

bool nvmf_nv44_gart_fill(ByteView table, uint64_t dummy) {
  uint32_t page = 0;
  if (!page_number_27(dummy, &page) || table.size() == 0 || table.size() % 16 != 0) [[unlikely]] return false;
  const uint32_t p[4] = {page, page, page, page};
  for (uint64_t g = 0; g < table.size() / 16; ++g) {
    if (!nv44_store_group(table, static_cast<uint32_t>(g), p)) [[unlikely]] return false;
  }
  return true;
}

bool nvmf_nv41_gart_init(driver::IRegisterSpace& bar0, uint64_t table_address) {
  if ((table_address & 3) != 0 || table_address >= (uint64_t{1} << 32)) [[unlikely]] return false;
  bar0.write32(kGartNv41Table, 0x00000002u | static_cast<uint32_t>(table_address));
  bar0.set_bits32(kPbusPcie, 1u << 8);
  bar0.write32(kGartState, 0);
  return true;
}

bool nvmf_nv41_gart_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  bar0.write32(kGartNv41Flush, 0x22);
  const bool done = bar0.poll32(kGartNv41Flush, 1u << 5, 0, time, kPollTimeoutUs, kPollIntervalUs);
  bar0.write32(kGartNv41Flush, 0);
  return done;
}

bool nvmf_nv44_gart_init(driver::IRegisterSpace& bar0, uint64_t table_vram, uint64_t dummy, uint32_t pages) {
  if ((table_vram & (kNvmfNv44TableAlign - 1)) != 0 || pages == 0 || pages % 4 != 0) [[unlikely]] return false;
  if ((dummy & (kNvmfGartPage - 1)) != 0 || dummy >= (uint64_t{1} << 32) || uint64_t{pages / 4} * 4096 >= (uint64_t{1} << 32)) [[unlikely]] {
    return false;
  }
  const uint32_t vram = bar0.read32(kPfbCstatus);
  if (vram == 0xffffffffu) [[unlikely]] return false;
  // 1. The table's offset from the end of VRAM.
  const uint64_t below = ((table_vram >> 19) + 1) << 19;
  if (below > vram) [[unlikely]] return false;
  const uint32_t addr = static_cast<uint32_t>(vram - below);
  bar0.write32(kGartNv44Unnamed850, 0x80000000u);                 // 2.
  bar0.write32(kGartNv44Dummy, static_cast<uint32_t>(dummy));     // 3.
  bar0.write32(kGartNv44Size, (pages / 4) * 4096u);               // 4.
  bar0.write32(kGartNv44Unnamed850, 0x00008000u);                 // 5.
  bar0.set_bits32(kPbusPcie, 1u << 9);                            // 6.
  bar0.write32(kGartState, 0);                                    // 7.
  bar0.write32(kGartNv44Unnamed82c, 1);                           // 8.
  bar0.write32(kGartNv41Table, addr | 0x10);                      // 9.
  return true;
}

bool nvmf_nv44_gart_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint64_t gart_bytes) {
  if (gart_bytes < kNvmfGartPage || gart_bytes - kNvmfGartPage >= (uint64_t{1} << 32)) [[unlikely]] return false;
  bar0.write32(kGartNv44FlushLimit, static_cast<uint32_t>(gart_bytes - kNvmfGartPage));
  bar0.write32(kGartNv44Flush, 0x20);
  const bool done = bar0.poll32(kGartNv44Flush, 1u << 0, 0, time, kPollTimeoutUs, kPollIntervalUs);
  bar0.write32(kGartNv44Flush, 0);
  return done;
}

// ---- DMA objects ----

bool nvmf_nv04_dma_object(ByteView object, uint32_t cls, NvMemFifoDmaTarget target, NvMemFifoDmaAccess access, uint64_t start, uint64_t limit) {
  if (cls > 0xfff || start >= (uint64_t{1} << 32) || limit >= (uint64_t{1} << 32) || limit > 0xffffffffull - start) [[unlikely]] return false;
  if (target == Tg::Vm) {
    target = Tg::Pci;
    access = Ac::ReadWrite;
  } else if (access == Ac::Vm) [[unlikely]] {
    return false;
  }
  static constexpr uint32_t kTargets[4] = {0, 0x00003000, 0x00023000, 0x00033000};
  static constexpr uint32_t kAccess[4] = {0, 0, 0x00004000, 0x00008000};
  const uint32_t frame = (access == Ac::ReadOnly ? 0u : 2u) | (static_cast<uint32_t>(start) & 0xfffff000u);
  const uint32_t words[4] = {cls | kTargets[static_cast<uint8_t>(target)] | kAccess[static_cast<uint8_t>(access)] |
                                 ((static_cast<uint32_t>(start) & 0xfff) << 20),
                             static_cast<uint32_t>(limit), frame, frame};
  return store_words(object, words);
}

bool nvmf_nv04_gart_dma_object(ByteView object, ConstByteView gart, uint32_t cls, uint64_t start, uint64_t limit) {
  uint32_t word0 = 0, gart_limit = 0;
  if (!nvmf_load32(gart, 0, &word0) || !nvmf_load32(gart, 4, &gart_limit) || word0 != kNvmfNv04GartWord0) [[unlikely]] return false;
  // Start 0 is the page list itself: the caller uses the GART object, not a copy.
  if (start == 0 || cls > 0xfff || limit > gart_limit || start > gart_limit - limit) [[unlikely]] return false;
  uint32_t entry = 0;
  if (!nvmf_load32(gart, 8 + 4 * (start >> 12), &entry) || (entry & 1) == 0) [[unlikely]] return false;
  const uint32_t frame = 2u | (entry & 0xfffff000u);
  const uint32_t words[4] = {cls | 0x00023000u | ((static_cast<uint32_t>(start) & 0xfff) << 20), static_cast<uint32_t>(limit), frame, frame};
  return store_words(object, words);
}

NvMemFifoDmaObject nvmf_dma_object_defaults(const NvMemFifoChip& chip, NvMemFifoDmaTarget target, uint64_t start, uint64_t limit) {
  NvMemFifoDmaObject o;
  o.target = target;
  o.start = start;
  o.limit = limit;
  const bool nv50 = nv50_family(chip);
  if (target == Tg::Vm) {
    o.access = Ac::Vm;
    o.priv = 0;
    o.part = 0;
    o.comp = nv50 ? 3 : 0;
    o.kind = nv50 ? 0x7f : 0xff;
  } else {
    o.access = Ac::ReadWrite;
    o.priv = 1;
    o.part = nv50 ? 1 : 2;
    o.comp = 0;
    o.kind = 0;
  }
  return o;
}

bool nvmf_nv50_dma_object(const NvMemFifoChip& chip, const NvMemFifoDmaObject& o, ByteView object) {
  const bool nv50 = nv50_family(chip);
  const bool gf100 = chip.generation == G::Fermi && chip.chipset < 0xd9;
  if (!nv50 && !gf100) [[unlikely]] return false;
  if (o.cls > 0xffff || o.priv > 2 || o.part > 3 || o.start > o.limit || o.limit >= k40Bits) [[unlikely]] return false;
  if (o.target != Tg::Vm && o.access == Ac::Vm) [[unlikely]] return false;
  if (nv50) {
    if (o.kind > 0x7f || o.comp > 3 || o.encryption > 2 || o.comptag_base > 0xfff || o.comptag_limit > 0xfff) [[unlikely]] return false;
    if (o.encryption != 0 && chip.generation == G::Nv50) [[unlikely]] return false;   // G84+
  } else if (o.comp != 0 || o.encryption != 0 || o.comptag_base != 0 || o.comptag_limit != 0 || o.comp_base != 0) [[unlikely]] {
    return false;
  }
  static constexpr uint32_t kTargets[4] = {0, 0x10000, 0x20000, 0x30000};
  static constexpr uint32_t kAccess[4] = {0, 0x80000, 0x40000, 0x80000};   // write-only uses read-write
  uint32_t w0 = (uint32_t{o.kind} << 22) | (uint32_t{o.priv} << 20) | kTargets[static_cast<uint8_t>(o.target)] |
                kAccess[static_cast<uint8_t>(o.access)] | o.cls;
  uint32_t w4 = 0, w5 = uint32_t{o.part} << 16;
  if (nv50) {
    w0 |= uint32_t{o.comp} << 29;
    w4 = o.comptag_base | (uint32_t{o.comptag_limit} << 16);
    w5 |= o.comp_base | (uint32_t{o.encryption} << 18);
  }
  const uint32_t words[6] = {w0,
                             static_cast<uint32_t>(o.limit),
                             static_cast<uint32_t>(o.start),
                             static_cast<uint32_t>(((o.limit >> 32) << 24) | (o.start >> 32)),
                             w4,
                             w5};
  return store_words(object, words);
}

bool nvmf_display_dma_object(const NvMemFifoChip& chip, NvMemFifoDmaTarget target, NvMemFifoDmaAccess access, uint64_t start, uint64_t limit,
                             uint8_t kind, bool small_pages, ByteView object) {
  if ((start & 0xff) != 0 || start > limit) [[unlikely]] return false;
  const bool v03 = chip.at_least(G::Volta);
  const bool gf119 = !v03 && chip.chipset >= 0xd9 && chip.at_least(G::Fermi);
  if (gf119) {
    // GF119-GP10x: VRAM (target 9) and VM targets only; no access field.
    if (target == Tg::Pci || target == Tg::PciNonSnooped) [[unlikely]] return false;
    if (access == Ac::ReadOnly || access == Ac::WriteOnly || limit >= k40Bits) [[unlikely]] return false;
    const uint32_t words[6] = {(uint32_t{kind} << 20) | (uint32_t{small_pages} << 6) | (target == Tg::Vram ? 9u : 0u),
                               static_cast<uint32_t>(start >> 8), static_cast<uint32_t>(limit >> 8), 0, 0, 0};
    return store_words(object, words);
  }
  if (!v03 || chip.tegra) [[unlikely]] return false;
  // GV100+: TARGET_NODE 1 VRAM, 3 PCI coherent, 2 PCI; bit 2 read-write; start and limit >> 8 over 39 bits.
  if (target == Tg::Vm || access == Ac::Vm || access == Ac::WriteOnly || limit >= (uint64_t{1} << 47)) [[unlikely]] return false;
  static constexpr uint32_t kTargets[4] = {0, 1, 3, 2};
  const uint32_t w0 = (kind != 0 ? 0x00100000u : 0u) | (small_pages ? 0x40u : 0u) | (access == Ac::ReadWrite ? 4u : 0u) |
                      kTargets[static_cast<uint8_t>(target)];
  const uint32_t words[5] = {w0, static_cast<uint32_t>(start >> 8), static_cast<uint32_t>(start >> 40), static_cast<uint32_t>(limit >> 8),
                             static_cast<uint32_t>(limit >> 40)};
  return store_words(object, words);
}

// ---- NV50-family channel instance block ----

bool nvmf_nv50_channel_layout(const NvMemFifoChip& chip, NvMemFifoNv50Channel* out) {
  NvMemFifoNv50Channel l;
  *out = l;
  if (!nv50_family(chip)) [[unlikely]] return false;
  if (chip.generation == G::Nv50) {
    l = NvMemFifoNv50Channel{0x0000, 0x200, 0x0200, 0x1200, 0x0400, 0x1000, 0x1400, 0x4000, 0x5400, 0x8000};
  } else {
    l = NvMemFifoNv50Channel{0x5400, 0x100, 0x0000, 0x200, 0x4400, 0x1000, 0x0200, 0x4000, 0x5500, 0x8000};
  }
  *out = l;
  return true;
}

Optional<uint32_t> nvmf_nv50_engine_slot(const NvMemFifoChip& chip, uint32_t engine) {
  if (chip.generation == G::Nv50) {
    if (engine == 1) return uint32_t{0x200};
    if (engine == 2) return uint32_t{0x260};
    return {};
  }
  if (chip.generation != G::G84) return {};
  // 1 GR +0x20, 2 MPEG/MSPPP +0x60, 3 CE +0xc0, 4 VP/MSPDEC +0x40, 5 CIPHER/SEC +0xa0, 6 BSP/MSVLD +0x80.
  static constexpr uint32_t kSlots[7] = {0, 0x20, 0x60, 0xc0, 0x40, 0xa0, 0x80};
  if (engine == 0 || engine > 6) return {};
  return kSlots[engine];
}

bool nvmf_nv50_engine_bind(ByteView record, uint64_t start, uint64_t size) {
  if (size == 0 || start >= k40Bits || size > k40Bits - start) [[unlikely]] return false;
  const uint64_t limit = start + size - 1;
  const uint32_t words[6] = {0x00190000u, static_cast<uint32_t>(limit), static_cast<uint32_t>(start),
                             static_cast<uint32_t>(((limit >> 32) << 24) | (start >> 32)), 0, 0};
  return store_words(record, words);
}

bool nvmf_nv50_engine_unbind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t engine,
                             uint64_t instance_address, ByteView record) {
  if (!nvmf_nv50_engine_slot(chip, engine).has_value() || record.size() < 24) [[unlikely]] return false;
  if ((instance_address & 0xfff) != 0 || (instance_address >> 12) >= 0xffffffffull) [[unlikely]] return false;
  const bool nv50 = chip.generation == G::Nv50;
  const uint32_t saved = bar0.read32(nv50 ? kNv50Unload : kG84Unload);
  if (nv50) bar0.write32(kNv50Unload, saved | 1);
  else bar0.write32(kG84Unload, (saved & ~0x3fu) | (1u << (engine - 1)));
  bar0.write32(kContextUnload, static_cast<uint32_t>(instance_address >> 12));
  const bool done = driver::IRegisterSpace::poll(time, kPollTimeoutUs, kPollIntervalUs,
                                                 [&] { return bar0.read32(kContextUnload) != 0xffffffffu; });
  bar0.write32(nv50 ? kNv50Unload : kG84Unload, saved);
  const uint32_t zeros[6] = {0, 0, 0, 0, 0, 0};
  if (!store_words(record, zeros)) [[unlikely]] return false;
  return done;
}

}  // namespace hardware::nv_memfifo
