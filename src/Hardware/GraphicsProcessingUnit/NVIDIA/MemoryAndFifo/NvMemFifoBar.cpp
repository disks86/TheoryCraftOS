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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBar.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using A = NvMemFifoAperture;
using G = NvMemFifoGeneration;
using W = NvMemFifoWait;

constexpr uint32_t kRemap = 0x001900;
constexpr uint32_t kRemapWords = 8;
constexpr uint32_t kBarBlock = 0x001704;
constexpr uint32_t kBarBlockWhichBars = 0x40000000;
constexpr uint32_t kBar1Dma = 0x001708;
constexpr uint32_t kBar2Dma = 0x00170c;
constexpr uint32_t kDmaMode = 0x80000000;
constexpr uint32_t kBar1Binding = 0x001704;
constexpr uint32_t kBar2Binding = 0x001714;
constexpr uint32_t kTu102Bar1Binding = 0xb80f40;
constexpr uint32_t kTu102Bar2Binding = 0xb80f48;
constexpr uint32_t kBindingValid = 0x80000000;
constexpr uint32_t kBar2Halve = 0x40000000;
constexpr uint32_t kDmaObjectBytes = 24;
constexpr uint64_t kBit40 = uint64_t{1} << 40;

bool nv50_family(const NvMemFifoChip& chip) { return chip.generation == G::Nv50 || chip.generation == G::G84; }

bool gf100_bars(const NvMemFifoChip& chip) { return chip.known() && chip.at_least(G::Fermi) && !chip.tegra && !chip.gsp_only; }

uint32_t binding_register(const NvMemFifoChip& chip, uint32_t bar) {
  if (chip.at_least(G::Turing)) return bar == 1 ? kTu102Bar1Binding : kTu102Bar2Binding;
  return bar == 1 ? kBar1Binding : kBar2Binding;
}

// A DMA object of the BAR block: 16-byte aligned (selector x 16), after the page directory, inside the block.
bool dma_offset_ok(uint32_t offset, uint32_t pd_end) {
  return (offset & 0xf) == 0 && offset >= pd_end && offset <= kNvmfNv50BarBlockBytes - kDmaObjectBytes;
}

}  // namespace

bool nvmf_nv50_bar_dma_object(ByteView object, uint64_t start, uint64_t bytes) {
  if (bytes == 0 || start >= kBit40 || bytes > kBit40 - start) [[unlikely]] return false;
  const uint64_t limit = start + bytes - 1;
  return nvmf_store32(object, 0x00, 0x7fc00000) && nvmf_store32(object, 0x04, static_cast<uint32_t>(limit)) &&
         nvmf_store32(object, 0x08, static_cast<uint32_t>(start)) &&
         nvmf_store32(object, 0x0c, (static_cast<uint32_t>(limit >> 32) << 24) | static_cast<uint32_t>(start >> 32)) &&
         nvmf_store32(object, 0x10, 0) && nvmf_store32(object, 0x14, 0);
}

NvMemFifoWait nvmf_nv50_bar_setup(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                  const NvMemFifoNv50Bars& bars) {
  if (!nv50_family(chip)) [[unlikely]] return W::Unsupported;
  const uint32_t pd_end = chip.nv50_pd_offset + 0x4000;
  if ((bars.instance_address & 0xfff) != 0 || bars.instance_address >= kBit40 || bars.block.size() < kNvmfNv50BarBlockBytes) [[unlikely]]
    return W::BadArgument;
  if (!dma_offset_ok(bars.bar1_dma_offset, pd_end) || !dma_offset_ok(bars.bar2_dma_offset, pd_end)) [[unlikely]] return W::BadArgument;
  const uint32_t lo = bars.bar1_dma_offset < bars.bar2_dma_offset ? bars.bar1_dma_offset : bars.bar2_dma_offset;
  const uint32_t hi = bars.bar1_dma_offset < bars.bar2_dma_offset ? bars.bar2_dma_offset : bars.bar1_dma_offset;
  if (hi - lo < kDmaObjectBytes) [[unlikely]] return W::BadArgument;   // the two objects overlap
  if (bars.bar1_bytes == 0 || bars.bar1_bytes > kBit40 || bars.bar2_bytes == 0 || bars.bar2_bytes > kBit40 - kNvmfNv50Bar2Start) [[unlikely]]
    return W::BadArgument;

  for (uint32_t i = 0; i < kRemapWords; ++i) bar0.write32(kRemap + 4 * i, 0);
  if (!nvmf_nv50_bar_dma_object(bars.block.subview(bars.bar2_dma_offset), kNvmfNv50Bar2Start, bars.bar2_bytes)) [[unlikely]]
    return W::BadArgument;
  const uint32_t block = static_cast<uint32_t>(bars.instance_address >> 12);
  bar0.write32(kBarBlock, block);                          // the peephole
  bar0.write32(kBarBlock, kBarBlockWhichBars | block);     // the BARs
  bar0.write32(kBar2Dma, kDmaMode | (bars.bar2_dma_offset >> 4));
  if (!nvmf_nv50_bar_dma_object(bars.block.subview(bars.bar1_dma_offset), 0, bars.bar1_bytes)) [[unlikely]] return W::BadArgument;
  bar0.write32(kBar1Dma, kDmaMode | (bars.bar1_dma_offset >> 4));
  return nvmf_bar_flush(chip, bar0, time);
}

NvMemFifoWait nvmf_nv50_bar_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) {
  if (!nv50_family(chip)) [[unlikely]] return W::Unsupported;
  bar0.write32(kBar2Dma, 0);
  bar0.write32(kBar1Dma, 0);
  return W::Ok;
}

Optional<uint32_t> nvmf_gf100_bar_binding(const NvMemFifoGf100Bar& bar) {
  if (bar.bar != 1 && bar.bar != 2) [[unlikely]] return {};
  if (bar.halve && bar.bar != 2) [[unlikely]] return {};
  if ((bar.block_address & 0xfff) != 0 || bar.block_address >= kBit40) [[unlikely]] return {};
  uint32_t target = 0;
  switch (bar.block_aperture) {
    case A::Vram: target = 0; break;
    case A::SystemCoherent: target = 2; break;
    case A::SystemNonCoherent: target = 3; break;
    case A::Peer: return {};
  }
  return kBindingValid | (bar.halve ? kBar2Halve : 0u) | (target << 28) | static_cast<uint32_t>(bar.block_address >> 12);
}

NvMemFifoWait nvmf_gf100_bar_bind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                  const NvMemFifoGf100Bar& bar) {
  if (!gf100_bars(chip)) [[unlikely]] return W::Unsupported;
  const Optional<uint32_t> binding = nvmf_gf100_bar_binding(bar);
  if (!binding.has_value() || bar.bar_bytes < 0x1000 || bar.bar_bytes > (uint64_t{1} << chip.va_bits)) [[unlikely]] return W::BadArgument;
  NvMemFifoPdb space = bar.space;
  space.limit = (bar.halve ? bar.bar_bytes / 2 : bar.bar_bytes) - 1;
  if (!nvmf_bind_instance_pdb(chip, bar.block, space)) [[unlikely]] return W::BadArgument;
  bar0.write32(binding_register(chip, bar.bar), binding.value());
  return nvmf_bar_bind_wait(chip, bar0, time, bar.bar);
}

NvMemFifoWait nvmf_gf100_bar_unbind(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t bar) {
  if (!gf100_bars(chip)) [[unlikely]] return W::Unsupported;
  if (bar != 1 && bar != 2) [[unlikely]] return W::BadArgument;
  bar0.clear_bits32(binding_register(chip, bar), kBindingValid);
  return nvmf_bar_bind_wait(chip, bar0, time, bar);
}

}  // namespace hardware::nv_memfifo
