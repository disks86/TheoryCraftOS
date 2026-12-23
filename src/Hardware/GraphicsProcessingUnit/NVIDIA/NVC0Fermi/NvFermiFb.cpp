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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFbSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {
namespace nvmf = hardware::nv_memfifo;
namespace {

using W = nvmf::NvMemFifoWait;

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint64_t k40Bits = uint64_t{1} << 40;
constexpr uint64_t kTrainWaitUs = 500;

// PCI configuration space (PCI 3.0 6.2.5.1).
constexpr uint16_t kPciCommand = 0x04;
constexpr uint32_t kPciCommandMemory = 1u << 1;
constexpr uint16_t kPciBar0 = 0x10;
constexpr uint32_t kBarIo = 1u << 0;
constexpr uint32_t kBarType64 = 2u << 1;
constexpr uint32_t kBarTypeMask = 3u << 1;
constexpr uint32_t kBarPrefetchable = 1u << 3;
constexpr uint32_t kBarAddressMask = ~uint32_t{0xf};

// 9.8.
constexpr uint8_t kTrain0[12] = {0x00, 0xff, 0x55, 0xaa, 0x33, 0xcc, 0x00, 0xff, 0xff, 0x00, 0xff, 0x00};
constexpr uint32_t kTrain1[12] = {0x00000000, 0xffffffff, 0x55555555, 0xaaaaaaaa, 0x33333333, 0xcccccccc,
                                  0xf0f0f0f0, 0x0f0f0f0f, 0x00ff00ff, 0xff00ff00, 0x0000ffff, 0xffff0000};

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

bool bar_ok(const NvFermiBarInfo& bar, uint64_t min_bytes, uint64_t max_bytes) {
  return power_of_two(bar.bytes) && bar.bytes >= min_bytes && bar.bytes <= max_bytes && (bar.base & (bar.bytes - 1)) == 0 && bar.base != 0;
}

// One memory BAR at configuration offset `offset`: base, size and type; `slots` is 1 or 2 (a 64-bit BAR takes the next register too).
NvFermiStatus size_one(const IPciBus& pci, PciAddress address, uint16_t offset, NvFermiBarInfo* out, uint32_t* slots) {
  const uint32_t low = pci.read32(address, offset);
  if (low == kAllOnes) [[unlikely]] return NvFermiStatus::NoDevice;
  if ((low & kBarIo) != 0) [[unlikely]] return NvFermiStatus::DeviceError;
  const bool is64 = (low & kBarTypeMask) == kBarType64;
  uint32_t high = 0;
  if (is64) high = pci.read32(address, static_cast<uint16_t>(offset + 4));
  pci.write32(address, offset, kAllOnes);
  if (is64) pci.write32(address, static_cast<uint16_t>(offset + 4), kAllOnes);
  const uint32_t low_mask = pci.read32(address, offset) & kBarAddressMask;
  const uint32_t high_mask = is64 ? pci.read32(address, static_cast<uint16_t>(offset + 4)) : kAllOnes;
  pci.write32(address, offset, low);
  if (is64) pci.write32(address, static_cast<uint16_t>(offset + 4), high);
  const uint64_t mask = (uint64_t{high_mask} << 32) | low_mask;
  if (low_mask == 0) [[unlikely]] return NvFermiStatus::DeviceError;   // an unimplemented BAR
  NvFermiBarInfo bar;
  bar.base = (uint64_t{high} << 32 | low) & ~uint64_t{0xf};
  bar.bytes = ~mask + 1;   // the lowest writable address bit is the size (bits above 31 all writable for a 32-bit BAR)
  bar.is_64bit = is64;
  bar.prefetchable = (low & kBarPrefetchable) != 0;
  *out = bar;
  *slots = is64 ? 2 : 1;
  return NvFermiStatus::Ok;
}

}  // namespace

bool nvf_memfifo_chip(const NvFermiChip& chip, nvmf::NvMemFifoChip* out) {
  if (!nvmf::nvmf_describe_chip(chip.chipset, out)) [[unlikely]] return false;
  return out->generation == nvmf::NvMemFifoGeneration::Fermi;
}

NvFermiStatus nvf_status_of(nvmf::NvMemFifoWait wait) {
  switch (wait) {
    case W::Ok: return NvFermiStatus::Ok;
    case W::Timeout: return NvFermiStatus::Timeout;
    case W::BadArgument: return NvFermiStatus::BadArgument;
    case W::Unsupported: return NvFermiStatus::Unsupported;
    case W::NoDevice: return NvFermiStatus::NoDevice;
  }
  return NvFermiStatus::DeviceError;
}

// ---- B1 ----

NvFermiStatus nvf_bar_layout(const NvFermiBarInfo& bar0, const NvFermiBarInfo& bar1, const NvFermiBarInfo& bar2, NvFermiBarLayout* out) {
  if (bar0.is_64bit || !bar_ok(bar0, kNvfBar0MinBytes, uint64_t{1} << 31)) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!bar_ok(bar1, kNvfBar1MinBytes, kNvfBar1MaxBytes)) [[unlikely]] return NvFermiStatus::BadArgument;
  if (!bar_ok(bar2, kNvfBar2MinBytes, uint64_t{1} << 40)) [[unlikely]] return NvFermiStatus::BadArgument;
  NvFermiBarLayout l;
  l.bar0 = bar0;
  l.bar1 = bar1;
  l.bar2 = bar2;
  l.bar2_index = bar1.is_64bit ? 3 : 2;
  *out = l;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_size_bars(const IPciBus& pci, PciAddress address, NvFermiBarLayout* out) {
  const uint32_t command = pci.read32(address, kPciCommand);
  if (command == kAllOnes) [[unlikely]] return NvFermiStatus::NoDevice;
  // Decoding off while a BAR holds all-ones, so the card never answers at a bogus address; the status half (bits 31:16) is
  // write-one-to-clear, so it is written back as 0.
  pci.write32(address, kPciCommand, command & 0xffffu & ~kPciCommandMemory);
  NvFermiBarInfo bars[3];
  uint16_t offset = kPciBar0;
  NvFermiStatus status = NvFermiStatus::Ok;
  for (NvFermiBarInfo& bar : bars) {
    uint32_t slots = 1;
    status = size_one(pci, address, offset, &bar, &slots);
    if (status != NvFermiStatus::Ok) [[unlikely]] break;
    offset = static_cast<uint16_t>(offset + 4 * slots);
  }
  pci.write32(address, kPciCommand, command & 0xffffu);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  return nvf_bar_layout(bars[0], bars[1], bars[2], out);
}

// ---- E1 ----

NvFermiStatus nvf_fb_detect(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiFb* out) {
  nvmf::NvMemFifoChip mc;
  if (!nvf_memfifo_chip(chip, &mc)) [[unlikely]] return NvFermiStatus::NotFermi;
  NvFermiFb fb;
  const nvmf::NvMemFifoVramStatus status = nvmf::nvmf_detect_vram(mc, bar0, nvmf::NvMemFifoVramInputs{}, &fb.vram);
  if (status == nvmf::NvMemFifoVramStatus::Dead) [[unlikely]] return NvFermiStatus::NoDevice;
  if (status != nvmf::NvMemFifoVramStatus::Ok) [[unlikely]] return NvFermiStatus::DeviceError;
  const NvFermiStatus fbpas = nvf_fb_enabled_fbpas(chip, bar0, &fb.fbpa_count, &fb.fbpa_enabled);
  if (fbpas != NvFermiStatus::Ok) [[unlikely]] return fbpas;
  *out = fb;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_fb_enabled_fbpas(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t* count, uint32_t* enabled) {
  const uint32_t fbps = bar0.read32(reg::kFbpCount);
  const uint32_t disabled = bar0.read32(reg::kFbpDisable);
  if (fbps == kAllOnes || disabled == kAllOnes) [[unlikely]] return NvFermiStatus::NoDevice;
  uint32_t fbpas = fbps;
  if (chip.fb == NvFermiFbImpl::Gf108) {
    fbpas = bar0.read32(reg::kFbpaCount);
    if (fbpas == kAllOnes) [[unlikely]] return NvFermiStatus::NoDevice;
  }
  if (fbpas == 0 || fbpas > 32) [[unlikely]] return NvFermiStatus::DeviceError;
  const uint32_t all = fbpas == 32 ? kAllOnes : (1u << fbpas) - 1;
  const uint32_t mask = all & ~disabled;
  if (mask == 0) [[unlikely]] return NvFermiStatus::DeviceError;
  *count = fbpas;
  *enabled = mask;
  return NvFermiStatus::Ok;
}

// ---- E2 ----

const char* nvf_ram_type_name(NvFermiRamType type) {
  switch (type) {
    case NvFermiRamType::Ddr2: return "DDR2";
    case NvFermiRamType::Ddr3: return "DDR3";
    case NvFermiRamType::Gddr3: return "GDDR3";
    case NvFermiRamType::Gddr5: return "GDDR5";
  }
  return "?";
}

NvFermiStatus nvf_ram_info(const nv_vbios::NvVbiosRom& rom, const nv_vbios::NvVbiosMemoryToken* token, uint32_t straps, NvFermiRamInfo* out) {
  if (token == nullptr || !token->m0203_lookup()) [[unlikely]] return NvFermiStatus::DeviceError;
  nv_vbios::NvVbiosRamcfg ramcfg;
  if (nv_vbios::ramcfg_index(rom, token, straps, &ramcfg) != nv_vbios::NvVbiosTableStatus::Ok) [[unlikely]] return NvFermiStatus::DeviceError;
  // Without an M0203 entry for the strap the rule falls back to the translation table, which carries no memory type.
  if (ramcfg.source != nv_vbios::NvVbiosRamcfg::Source::M0203 || !ramcfg.has_memory_type) [[unlikely]] return NvFermiStatus::DeviceError;
  NvFermiRamInfo info;
  info.strap = ramcfg.strap;
  info.ramcfg = ramcfg.index;
  switch (ramcfg.memory_type) {
    case nv_vbios::kMemoryDdr2: info.type = NvFermiRamType::Ddr2; break;
    case nv_vbios::kMemoryDdr3: info.type = NvFermiRamType::Ddr3; break;
    case nv_vbios::kMemoryGddr3: info.type = NvFermiRamType::Gddr3; break;
    case nv_vbios::kMemoryGddr5: info.type = NvFermiRamType::Gddr5; break;
    default: return NvFermiStatus::DeviceError;   // HBM2, GDDR5X, GDDR6: not on a Fermi board
  }
  *out = info;
  return NvFermiStatus::Ok;
}

// ---- E3 ----

NvFermiStatus nvf_mmu_init(const NvFermiChip& chip, driver::IRegisterSpace& bar0, bool big_page_64k, uint64_t flush_page) {
  nvmf::NvMemFifoChip mc;
  if (!nvf_memfifo_chip(chip, &mc)) [[unlikely]] return NvFermiStatus::NotFermi;
  if ((flush_page & 0xfff) != 0 || flush_page == 0 || flush_page >= k40Bits) [[unlikely]] return NvFermiStatus::BadArgument;
  if (bar0.read32(reg::kMmuControl) == kAllOnes) [[unlikely]] return NvFermiStatus::NoDevice;
  nvmf::NvMemFifoMmuSetup setup;
  setup.big_page = big_page_64k ? nvmf::NvMemFifoBigPage::Size64K : nvmf::NvMemFifoBigPage::Size128K;
  const NvFermiStatus mmu = nvf_status_of(nvmf::nvmf_mmu_setup(mc, bar0, setup));
  if (mmu != NvFermiStatus::Ok) [[unlikely]] return mmu;
  return nvf_status_of(nvmf::nvmf_set_flush_page(mc, bar0, flush_page));
}

// ---- E6 ----

NvFermiStatus nvf_tlb_invalidate(const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, nvmf::NvMemFifoAperture aperture,
                                 uint64_t page_directory, NvFermiTlbScope scope) {
  nvmf::NvMemFifoChip mc;
  if (!nvf_memfifo_chip(chip, &mc)) [[unlikely]] return NvFermiStatus::NotFermi;
  if (scope != NvFermiTlbScope::AllSpaces &&
      (aperture == nvmf::NvMemFifoAperture::Peer || (page_directory & 0xfff) != 0 || page_directory >= k40Bits)) [[unlikely]] {
    return NvFermiStatus::BadArgument;
  }
  // Bit 0 is "every page" (without it the trigger names one VA), bit 1 "every page directory", bit 2 "hub only": every page of every
  // directory is 3.
  const uint32_t type = scope == NvFermiTlbScope::Space ? 1u : scope == NvFermiTlbScope::BarSpace ? 5u : 3u;
  return nvf_status_of(nvmf::nvmf_tlb_invalidate(mc, bar0, time, aperture, page_directory, nvmf::nvmf_invalidate_from_type(type)));
}

NvFermiStatus nvf_bar_write_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  for (uint32_t pass = 0; pass < 2; ++pass) {
    bar0.write32(reg::kBarFlush, 1);
    uint32_t last = 0;
    if (!bar0.poll32(reg::kBarFlush, 1u << 1, 0, time, kNvfWaitUs, kNvfPollIntervalUs, &last)) [[unlikely]] {
      return last == kAllOnes ? NvFermiStatus::NoDevice : NvFermiStatus::Timeout;
    }
  }
  return NvFermiStatus::Ok;
}

// ---- E11 ----

void nvf_gddr5_load_patterns(driver::IRegisterSpace& bar0) {
  for (uint32_t i = 0; i < kNvfTrainPatterns; ++i) {
    const uint32_t t0 = kTrain0[i % 12];
    const uint32_t t1 = kTrain1[i % 12];
    bar0.write32(reg::kTrainIndexA, i << 8);
    bar0.write32(reg::kTrainIndexB, i << 8);
    bar0.write32(reg::kTrainPattern0a, 0x100 | t0);
    bar0.write32(reg::kTrainPattern0b, 0x100 | t0);
    bar0.write32(reg::kTrainPattern1a, t1);
    bar0.write32(reg::kTrainPattern1b, t1);
    bar0.write32(reg::kTrainPattern0a, t0);
    bar0.write32(reg::kTrainPattern0b, t0);
    bar0.write32(reg::kTrainPattern1a, t1);
    bar0.write32(reg::kTrainPattern1b, t1);
  }
}

NvFermiStatus nvf_gddr5_train(driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint32_t command, uint32_t fbpa_enabled) {
  const bool wait = (command & 0x80000000u) != 0;
  if (wait && fbpa_enabled == 0) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0.write32(reg::kTrainCommand0, command);
  bar0.write32(reg::kTrainCommand1, command);
  if (!wait) return NvFermiStatus::Ok;
  for (uint32_t mask = fbpa_enabled; mask != 0; mask &= mask - 1) {
    const uint32_t fbpa = static_cast<uint32_t>(__builtin_ctz(mask));
    uint32_t last = 0;
    if (!bar0.poll32(reg::kTrainStatus + fbpa * 0x1000, 0xf, 0, time, kTrainWaitUs, kNvfPollIntervalUs, &last)) [[unlikely]] {
      return last == kAllOnes ? NvFermiStatus::NoDevice : NvFermiStatus::Timeout;
    }
  }
  return NvFermiStatus::Ok;
}

// ---- E9 ----

bool nvf_dma_object(const NvFermiChip& chip, const NvFermiDmaObject& o, ByteView out) {
  if (out.size() < kNvfDmaObjectBytes || o.start > o.limit) [[unlikely]] return false;
  uint32_t words[6] = {};
  if (chip.nvd0) {
    // gf119: (kind << 20) | (page << 6) | target, start >> 8, limit >> 8. The form names only the VRAM target (0x9).
    if (o.target != NvFermiDmaTarget::Vram || (o.start & 0xff) != 0 || (o.limit >> 8) > 0xffffffffull) [[unlikely]] return false;
    words[0] = (uint32_t{o.kind} << 20) | (o.small_pages ? 1u << 6 : 0u) | 0x9u;
    words[1] = static_cast<uint32_t>(o.start >> 8);
    words[2] = static_cast<uint32_t>(o.limit >> 8);
  } else {
    // gf100: flags0 = class | kind << 22 | priv << 20 | target | access, limit and start low words, their high bytes, 0, flags5.
    if (o.limit >= k40Bits) [[unlikely]] return false;
    const bool vm = o.target == NvFermiDmaTarget::Vm;
    // A physical target needs an access and a privilege level; the VM target takes both from the VM.
    if (!vm && (o.access == NvFermiDmaAccess::Vm || o.priv == NvFermiDmaPriv::Vm)) [[unlikely]] return false;
    static constexpr uint32_t kTargets[4] = {0x00000, 0x10000, 0x20000, 0x30000};
    static constexpr uint32_t kAccess[3] = {0, 0x40000, 0x80000};
    words[0] = o.cls | (uint32_t{o.kind} << 22) | (static_cast<uint32_t>(o.priv) << 20) | kTargets[static_cast<uint8_t>(o.target)] |
               kAccess[static_cast<uint8_t>(o.access)];
    words[1] = static_cast<uint32_t>(o.limit);
    words[2] = static_cast<uint32_t>(o.start);
    words[3] = static_cast<uint32_t>(((o.limit >> 32) << 24) | (o.start >> 32));
    words[5] = (!vm && !o.explicit_arguments) ? 2u << 16 : 0u;
  }
  for (uint32_t i = 0; i < 6; ++i) {
    if (!nvmf::nvmf_store32(out, 4 * i, words[i])) [[unlikely]] return false;
  }
  return true;
}

}  // namespace hardware::nv_fermi
