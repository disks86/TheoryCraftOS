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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;
using W = NvMemFifoWait;

// PMC and PFIFO (5.4-5.7).
constexpr uint32_t kPmcEnable = 0x000200;
constexpr uint32_t kPmcEnablePfifo = 0x100;
constexpr uint32_t kPmcPbdmaEnable = 0x000204;
constexpr uint32_t kDelay0 = 0x002040;
constexpr uint32_t kTimeslice = 0x002044;
constexpr uint32_t kNv40Unk2058 = 0x002058;
constexpr uint32_t kIntr = 0x002100;
constexpr uint32_t kIntrEn = 0x002140;
constexpr uint32_t kPfifoEnable = 0x002200;
constexpr uint32_t kSubfifoEnable = 0x002204;
constexpr uint32_t kEngineSubfifoMask = 0x002208;   // + 4e (GF100)
constexpr uint32_t kRamht = 0x002210;
constexpr uint32_t kRamfc = 0x002214;
constexpr uint32_t kRamro = 0x002218;
constexpr uint32_t kNv40Ramfc = 0x002220;
constexpr uint32_t kNv40RamfcMode = 0x002230;
constexpr uint32_t kUserdBase = 0x002254;
constexpr uint32_t kCaches = 0x002500;
constexpr uint32_t kChswDebug1 = 0x00250c;
constexpr uint32_t kChannelTable = 0x002600;
constexpr uint32_t kEngineIntrEnable = 0x002628;
constexpr uint32_t kPbdmaRunlist = 0x002390;        // + 4p
constexpr uint32_t kFbTimeout = 0x002a04;
constexpr uint32_t kPbdmaCount = 0x002004;
constexpr uint32_t kCache1Push0 = 0x003200;
constexpr uint32_t kCache1Push1 = 0x003204;
constexpr uint32_t kCache1Pull0 = 0x003250;
constexpr uint32_t kTu102VirtualChannelCfg0 = 0xb65000;
constexpr uint32_t kPendingEnable = 0x80000000u;

// PBDMA registers, relative to the PBDMA's base (5.8).
constexpr uint32_t kPbdmaIntr0 = 0x108;
constexpr uint32_t kPbdmaIntr0En = 0x10c;
constexpr uint32_t kPbdmaTimeout = 0x12c;
constexpr uint32_t kPbdmaIntrStall = 0x13c;
constexpr uint32_t kPbdmaIntr1 = 0x148;
constexpr uint32_t kPbdmaIntr1En = 0x14c;
constexpr uint32_t kPbdmaIntr0EnSet = 0x170;
constexpr uint32_t kPbdmaIntr1EnSet = 0x180;
constexpr uint32_t kPbdmaBase = 0x040000;

// Runlist block (5.9).
constexpr uint32_t kRbChannelConfig = 0x004;
constexpr uint32_t kRbDoorbellConfig = 0x008;
constexpr uint32_t kRbPbdmaConfig = 0x010;
constexpr uint32_t kRbSubmit = 0x088;
constexpr uint32_t kRbPreempt = 0x098;
constexpr uint32_t kRbIntr0 = 0x100;
constexpr uint32_t kRbIntrEnSetTree = 0x120;    // + 8t
constexpr uint32_t kRbIntrEnClearTree = 0x140;  // + 8t
constexpr uint32_t kRbVector = 0x160;           // + 4t
constexpr uint32_t kRbVirtualChannelCfg0 = 0x300;
constexpr uint32_t kRbTree0Interrupts = 0x000f1307u;

constexpr uint32_t kCeNonStallVector = 0x104424;   // + 0x80 x instance

void pbdma_clear_and_enable(driver::IRegisterSpace& bar0, uint32_t base) {
  bar0.clear_bits32(base + kPbdmaIntrStall, 0x10000100u);
  bar0.write32(base + kPbdmaIntr0, 0xffffffffu);
  bar0.write32(base + kPbdmaIntr0En, 0xfffffeffu);
}

// The 0x000204 probe of 7.7: all-ones, read back, restore. Empty when it reads nothing or all-ones (no device).
Optional<uint32_t> probe_pbdmas(driver::IRegisterSpace& bar0) {
  const uint32_t old = bar0.read32(kPmcPbdmaEnable);
  bar0.write32(kPmcPbdmaEnable, 0xffffffffu);
  const uint32_t mask = bar0.read32(kPmcPbdmaEnable);
  bar0.write32(kPmcPbdmaEnable, old);
  if (mask == 0 || mask == 0xffffffffu) [[unlikely]] return {};
  return mask;
}

void count_mask(NvMemFifoPbdmas* p, uint32_t mask) {
  p->mask = mask;
  p->count = static_cast<uint32_t>(__builtin_popcount(mask));
}

}  // namespace

NvMemFifoWait nvmf_nv04_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, const NvMemFifoPraminLayout& layout,
                                  uint64_t vram_bytes) {
  if (!chip.known() || chip.at_least(G::Nv50)) [[unlikely]] return W::Unsupported;
  const uint32_t entries = layout.ramht_bytes / 8;
  if (entries < 512 || (entries & (entries - 1)) != 0 || (layout.ramht_offset & 0xff) != 0 || (layout.ramro_offset & 0xff) != 0 ||
      (layout.ramfc_offset & 0xff) != 0) [[unlikely]]
    return W::BadArgument;
  const bool nv40 = chip.generation == G::Nv40;
  const uint64_t kHalfMiB = 512 * 1024;
  if (nv40 && chip.nv44_class && (vram_bytes < kHalfMiB || vram_bytes - kHalfMiB + layout.ramfc_offset >= (uint64_t{1} << 32))) [[unlikely]]
    return W::BadArgument;
  const uint32_t log2_entries = static_cast<uint32_t>(__builtin_ctz(entries));

  bar0.write32(kDelay0, 0x000000ff);
  bar0.write32(kTimeslice, nv40 ? 0x2101ffffu : 0x0101ffffu);
  if (nv40) bar0.write32(kNv40Unk2058, 1);
  bar0.write32(kRamht, (3u << 24) | ((log2_entries - 9) << 16) | (layout.ramht_offset >> 8));
  bar0.write32(kRamro, layout.ramro_offset >> 8);
  if (!nv40) {
    bar0.write32(kRamfc, (layout.ramfc_offset >> 8) | (chip.generation == G::Nv17 ? 0x00010000u : 0u));
  } else {
    const uint16_t c = chip.chipset;
    if (c == 0x47 || c == 0x49 || c == 0x4b) {
      bar0.write32(kNv40RamfcMode, 1);
      bar0.write32(kNv40Ramfc, 0x00030000u | (layout.ramfc_offset >> 16));
    } else if (((c >= 0x40 && c <= 0x45) || c == 0x48) && !chip.nv44_class) {
      // 7.3 lists "0x40-0x45" and then "all others (NV44 class)"; 0x44 is itself the NV44 class, so it takes the NV44 form (status file).
      bar0.write32(kNv40Ramfc, 0x00030000u | (layout.ramfc_offset >> 16));
    } else {
      bar0.write32(kNv40RamfcMode, 0);
      bar0.write32(kNv40Ramfc, static_cast<uint32_t>((vram_bytes - kHalfMiB + layout.ramfc_offset) >> 16) | 0x00030000u);
    }
  }
  bar0.write32(kCache1Push1, chip.channels - 1);
  bar0.write32(kIntr, 0xffffffffu);
  bar0.write32(kIntrEn, 0xffffffffu);
  bar0.write32(kCache1Push0, 1);
  bar0.write32(kCache1Pull0, 1);
  bar0.write32(kCaches, 1);
  return W::Ok;
}

NvMemFifoWait nvmf_nv50_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint64_t runlist) {
  if (chip.generation != G::Nv50 && chip.generation != G::G84) [[unlikely]] return W::Unsupported;
  if ((runlist & 0xfff) != 0 || runlist >= (uint64_t{1} << 40)) [[unlikely]] return W::BadArgument;
  bar0.clear_bits32(kPmcEnable, kPmcEnablePfifo);
  bar0.set_bits32(kPmcEnable, kPmcEnablePfifo);
  bar0.write32(kChswDebug1, 0x6f3cfc34);
  bar0.write32(kTimeslice, 0x01003fff);
  bar0.write32(kIntr, 0xffffffffu);
  bar0.write32(kIntrEn, 0xbfffffffu);
  for (uint32_t c = 0; c < 128; ++c) bar0.write32(kChannelTable + 4 * c, 0);
  NvMemFifoRunlistTarget target;
  target.address = runlist;
  const NvMemFifoWait wait = nvmf_runlist_submit(chip, bar0, time, target, 0);
  if (wait != W::Ok) [[unlikely]] return wait;
  bar0.write32(kCache1Push0, 1);
  bar0.write32(kCache1Pull0, 1);
  bar0.write32(kCaches, 1);
  return W::Ok;
}

NvMemFifoWait nvmf_gf100_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t userd_bar1, NvMemFifoPbdmas* pbdmas) {
  *pbdmas = NvMemFifoPbdmas{};
  if (chip.generation != G::Fermi) [[unlikely]] return W::Unsupported;
  if ((userd_bar1 & 0xfff) != 0 || (userd_bar1 >> 12) > 0x0fffffffu) [[unlikely]] return W::BadArgument;
  const Optional<uint32_t> mask = probe_pbdmas(bar0);
  if (!mask.has_value()) [[unlikely]] return W::NoDevice;
  count_mask(pbdmas, mask.value());
  bar0.write32(kPmcPbdmaEnable, mask.value());
  bar0.write32(kSubfifoEnable, mask.value());
  if ((mask.value() & 7) == 7) {
    // GR on PBDMA 0; PVP, PMSPP, PMSVLD and PCE1 on PBDMA 1; PCE0 on PBDMA 2 (a set bit forbids that PBDMA).
    constexpr uint32_t kSelect[6] = {~1u, ~2u, ~2u, ~2u, ~4u, ~2u};
    for (uint32_t e = 0; e < 6; ++e) bar0.write32(kEngineSubfifoMask + 4 * e, kSelect[e]);
  }
  bar0.set_bits32(kFbTimeout, 0xbfffffffu);
  for (uint32_t p = 0; p < kNvmfMaxPbdmas; ++p) {
    if (mask.value() & (1u << p)) pbdma_clear_and_enable(bar0, kPbdmaBase + chip.pbdma_stride * p);
  }
  bar0.set_bits32(kPfifoEnable, 1);
  bar0.write32(kUserdBase, 0x10000000u | static_cast<uint32_t>(userd_bar1 >> 12));
  bar0.write32(kIntr, 0xffffffffu);
  bar0.write32(kIntrEn, 0x7fffffffu);
  bar0.write32(kEngineIntrEnable, 1);
  return W::Ok;
}

NvMemFifoWait nvmf_gk104_fifo_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t userd_bar1, NvMemFifoPbdmas* pbdmas,
                                   NvMemFifoTopology* topology) {
  *pbdmas = NvMemFifoPbdmas{};
  *topology = NvMemFifoTopology{};
  if (!chip.known() || !chip.at_least(G::Kepler) || chip.at_least(G::Ampere)) [[unlikely]] return W::Unsupported;
  const bool turing = chip.generation == G::Turing;
  const bool global_userd = !chip.at_least(G::Volta);
  if (global_userd && ((userd_bar1 & 0xfff) != 0 || (userd_bar1 >> 12) > 0x0fffffffu)) [[unlikely]] return W::BadArgument;

  // Step 1: the PBDMA mask.
  uint32_t mask = 0;
  if (chip.chipset < 0x120) {
    const Optional<uint32_t> probed = probe_pbdmas(bar0);
    if (!probed.has_value()) [[unlikely]] return W::NoDevice;
    mask = probed.value();
  } else {
    const uint32_t raw = bar0.read32(kPbdmaCount);
    const uint32_t count = raw & 0xff;
    if (raw == 0xffffffffu || count == 0 || count > kNvmfMaxPbdmas) [[unlikely]] return W::NoDevice;
    mask = count == 32 ? 0xffffffffu : (1u << count) - 1;
  }
  count_mask(pbdmas, mask);
  if (turing) {
    bar0.set_bits32(kTu102VirtualChannelCfg0, kPendingEnable);   // doorbells work only after this (16)
  } else {
    bar0.write32(kPmcPbdmaEnable, mask);
    bar0.set_bits32(kFbTimeout, 0xbfffffffu);                    // step 2
  }

  // Step 3: PBDMA interrupts.
  const bool gk208 = chip.chipset >= 0x106;
  for (uint32_t p = 0; p < kNvmfMaxPbdmas; ++p) {
    if (!(mask & (1u << p))) continue;
    const uint32_t base = kPbdmaBase + chip.pbdma_stride * p;
    pbdma_clear_and_enable(bar0, base);
    bar0.write32(base + kPbdmaIntr1, 0xffffffffu);
    bar0.write32(base + kPbdmaIntr1En, 0xffffffffu);
    if (gk208) bar0.write32(base + kPbdmaTimeout, 0x000f4240);
  }

  // Step 4: engines and the PBDMA-to-runlist map.
  if (!nvmf_ptop_read(chip, bar0, topology)) [[unlikely]] return W::NoDevice;
  for (uint32_t p = 0; p < kNvmfMaxPbdmas; ++p) {
    if (mask & (1u << p)) pbdmas->runlists[p] = bar0.read32(kPbdmaRunlist + 4 * p);
  }

  // Step 5 and 6.
  if (global_userd) bar0.write32(kUserdBase, 0x10000000u | static_cast<uint32_t>(userd_bar1 >> 12));
  bar0.write32(kIntr, 0xffffffffu);
  bar0.write32(kIntrEn, 0x7fffffffu);
  return W::Ok;
}

NvMemFifoWait nvmf_fifo_nonstall_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, bool enable) {
  if (!chip.known() || !chip.at_least(G::G84) || chip.at_least(G::Ampere)) [[unlikely]] return W::Unsupported;
  const uint32_t bit = chip.generation == G::G84 ? (1u << 30) : (1u << 31);
  bar0.update32(kIntrEn, bit, enable ? bit : 0u);
  return W::Ok;
}

NvMemFifoWait nvmf_ga100_runlist_read(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t block, NvMemFifoRunlistBlock* out) {
  *out = NvMemFifoRunlistBlock{};
  if (!chip.known() || !chip.per_runlist_blocks || chip.gsp_only) [[unlikely]] return W::Unsupported;
  if (block == 0 || (block & 0x3ff) != 0 || block > 0x00fffc00u) [[unlikely]] return W::BadArgument;
  const uint32_t channel_config = bar0.read32(block + kRbChannelConfig);
  if (channel_config == 0xffffffffu) [[unlikely]] return W::NoDevice;
  out->base = block;
  out->channels = 1u << (channel_config & 0xf);
  out->channel_ram = channel_config & 0xfffffff0u;
  out->doorbell_id = static_cast<uint16_t>(bar0.read32(block + kRbDoorbellConfig) >> 16);
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t cfg = bar0.read32(block + kRbPbdmaConfig + 4 * i);
    out->pbdma[i].valid = (cfg >> 31) & 1;
    out->pbdma[i].id = static_cast<uint8_t>(cfg & 0xff);
    out->pbdma[i].base = cfg & 0x03fffc00u;
    if (out->pbdma[i].valid && out->pbdma[i].base < kPbdmaBase) [[unlikely]] return W::NoDevice;
  }
  out->vector[0] = bar0.read32(block + kRbVector) & 0xfff;
  out->vector[1] = bar0.read32(block + kRbVector + 4) & 0xfff;
  return W::Ok;
}

NvMemFifoWait nvmf_ga100_runlist_init(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t block, NvMemFifoRunlistBlock* out) {
  const NvMemFifoWait read = nvmf_ga100_runlist_read(chip, bar0, block, out);
  if (read != W::Ok) [[unlikely]] return read;
  bar0.write32(block + kRbSubmit, 0);
  bar0.write32(block + kRbPreempt, 0);
  bar0.set_bits32(block + kRbVirtualChannelCfg0, kPendingEnable);
  bar0.write32(block + kRbIntr0, 0xffffffffu);
  bar0.write32(block + kRbIntrEnClearTree, 0xffffffffu);
  bar0.write32(block + kRbIntrEnSetTree, kRbTree0Interrupts);
  bar0.write32(block + kRbIntrEnClearTree + 8, 0xffffffffu);
  bar0.write32(block + kRbIntrEnSetTree + 8, 0);
  for (const NvMemFifoRunlistBlock::Pbdma& p : out->pbdma) {
    if (!p.valid) continue;
    bar0.write32(p.base + kPbdmaIntr0, 0xffffffffu);
    bar0.write32(p.base + kPbdmaIntr1, 0xffffffffu);
    bar0.write32(p.base + kPbdmaIntr0EnSet, 0xffffffffu);
    bar0.write32(p.base + kPbdmaIntr1EnSet, 0xffffffffu);
  }
  return W::Ok;
}

Optional<uint32_t> nvmf_ga100_ce_nonstall_vector(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t instance) {
  if (!chip.known() || !chip.per_runlist_blocks || chip.gsp_only || instance > 0x1f) [[unlikely]] return {};
  return bar0.read32(kCeNonStallVector + 0x80 * instance) & 0xfff;
}

}  // namespace hardware::nv_memfifo
