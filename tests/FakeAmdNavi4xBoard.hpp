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

// Host tests only: a Navi 4x card as the registry sees it (docs/Hardware/AMD/Navi4x.md sections 1, 4; AmdgpuCore.md 4.1, 7.2):
//
// - FakeNavi4xPci: one PCI function with a 4 KiB configuration space. BARs behave as the PCI specification says: a write keeps only the
//   address bits above the BAR's size (so writing all ones and reading back gives the size mask), the type bits are read-only. BAR 0 is
//   64-bit prefetchable, BAR 2 64-bit prefetchable, BAR 5 32-bit. The command register keeps its low 16 bits; a BAR written while memory
//   decoding is on is counted (`bar_writes_while_decoding`, a sizing probe must switch decoding off). An optional Resizable BAR
//   capability for BAR 0 at 0x100. `dead` makes every read all ones.
// - The register BAR is FakeNavi4xGpu's model (made-up segment bases); MM_INDEX / MM_INDEX_HI / MM_DATA (fixed words 0, 6, 1) are
//   modelled over `vram_words`, the part of video memory beyond the CPU-visible aperture that the test fills (the discovery binary, the
//   PSP runtime database); MM_DATA writes land there too (the training data a resume restores).
// - The doorbell BAR is a 4 KiB RegisterModel; the frame-buffer BAR a FakeNavi4xVram of `aperture_bytes`.
// - FakeNavi4xSpaces lends the three windows through IRegisterSpaceSource and records every open().
// - make_navi4x_discovery() builds an IP discovery binary (tests/FakeAmdCoreDiscovery.hpp, written from AmdgpuCore.IpBlocks.md) that
//   lists every block with the fake bases and the IP versions of section 1.
//
// Assumptions of this model: the fixed registers MP0_SMN_C2PMSG_33 (word 0x16061) and RCC_CONFIG_MEMSIZE (word 0xDE3) are where
// AmdgpuCore.md 5.2 puts them, which the fake bases agree with (NBIO segment 2 at 0xD20, MP0 at 0x16000).
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include "FakeAmdCoreDiscovery.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreTables.hpp"

namespace drivertest {

class FakeNavi4xPci final : public hardware::IPciBus {
 public:
  struct Bar {
    uint64_t base = 0, size = 0;
    bool wide = false, prefetch = false;
  };

  FakeNavi4xPci(uint16_t device, uint8_t revision) {
    info.address = {3, 0, 0};
    info.vendor_id = 0x1002;
    info.device_id = device;
    info.class_code = 0x03;
    info.subclass = 0x00;
    info.prog_if = 0;
    space_[0] = 0x1002u | uint32_t{device} << 16;
    space_[1] = 0x0006;                                   // memory decoding and bus mastering on, as the firmware leaves the boot GPU
    space_[2] = 0x03000000u | revision;
  }

  void set_bar(uint8_t index, Bar bar) {
    bars_[index] = bar;
    space_[4 + index] = flags(index) | static_cast<uint32_t>(bar.base & ~0xFull);
    if (bar.wide) space_[5 + index] = static_cast<uint32_t>(bar.base >> 32);
  }
  // A Resizable BAR capability for BAR 0 whose control says `size_index` (1 MiB << index).
  void add_rebar(uint32_t size_index) {
    space_[0x100 / 4] = 0x00010015u;
    space_[0x104 / 4] = 0xFFFFFFF0u;
    space_[0x108 / 4] = (1u << 5) | (size_index << 8);
  }

  const char* name() const override { return "fake-navi4x-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t index, hardware::PciDeviceInfo* out) const override {
    if (index != 0) return false;
    *out = info;
    return true;
  }
  uint32_t read32(hardware::PciAddress a, uint16_t offset) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (dead || !mine(a) || (offset & 3) != 0 || offset >= 0x1000) return 0xFFFFFFFFu;
    return space_[offset / 4];
  }
  void write32(hardware::PciAddress a, uint16_t offset, uint32_t value) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (dead || !mine(a) || (offset & 3) != 0 || offset >= 0x1000) return;
    const uint32_t dword = offset / 4;
    if (dword == 1) {
      space_[1] = value & 0xFFFFu;
      ++command_writes;
      return;
    }
    if (dword >= 4 && dword <= 9) {
      if ((space_[1] & 2u) != 0) ++bar_writes_while_decoding;
      const uint32_t slot = dword - 4;
      if (slot > 0 && bars_[slot - 1].wide) {   // the high half of a 64-bit BAR
        const uint64_t mask = ~(bars_[slot - 1].size - 1);
        space_[dword] = value & static_cast<uint32_t>(mask >> 32);
      } else if (bars_[slot].size == 0) {
        space_[dword] = 0;
      } else {
        const uint64_t mask = ~(bars_[slot].size - 1);
        space_[dword] = (value & static_cast<uint32_t>(mask) & ~0xFu) | flags(static_cast<uint8_t>(slot));
      }
      return;
    }
    if (dword == 0x108 / 4) {   // the Resizable BAR control: only the size field is writable
      space_[dword] = (space_[dword] & ~0x3F00u) | (value & 0x3F00u);
      return;
    }
    if (dword >= 0x100 / 4) return;   // other capability dwords are read-only here
    space_[dword] = value;
  }
  uint64_t memory_bar(hardware::PciAddress a, uint8_t index) const override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!mine(a) || index > 5 || bars_[index].size == 0) return 0;
    uint64_t base = space_[4 + index] & ~0xFull;
    if (bars_[index].wide) base |= uint64_t{space_[5 + index]} << 32;
    return base;
  }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

  uint32_t command() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return space_[1];
  }
  void set_command(uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    space_[1] = value;
  }
  uint32_t bar_dword(uint8_t slot) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return space_[4 + slot];
  }

  hardware::PciDeviceInfo info{};
  bool dead = false;
  mutable uint32_t bar_writes_while_decoding = 0;
  mutable uint32_t command_writes = 0;

 private:
  bool mine(hardware::PciAddress a) const { return a.bus == info.address.bus && a.device == info.address.device && a.function == info.address.function; }
  uint32_t flags(uint8_t index) const { return (bars_[index].wide ? 0x4u : 0u) | (bars_[index].prefetch ? 0x8u : 0u); }

  mutable std::mutex mutex_;
  mutable uint32_t space_[1024] = {};
  Bar bars_[6];
};

class FakeNavi4xSpaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  struct Window {
    uint64_t base = 0;
    hardware::driver::IRegisterSpace* space = nullptr;
  };
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    opens.push_back({physical, bytes});
    if (refuse_base != 0 && physical == refuse_base) return nullptr;
    for (const Window& w : windows)
      if (w.base == physical) return w.space;
    return nullptr;
  }
  std::vector<Window> windows;
  std::vector<std::pair<uint64_t, uint64_t>> opens;
  uint64_t refuse_base = 0;

 private:
  std::mutex mutex_;
};

// A reserved-memory table (AmdgpuCore.IpBlocks.md mem_reserved_info_table_v1_0, header and the listed entries) for
// make_navi4x_discovery: each region {id, size, start}.
struct Navi4xReservedRegion {
  uint32_t id;
  uint64_t size, start;
};
inline std::vector<uint8_t> make_navi4x_reserved(const std::vector<Navi4xReservedRegion>& regions) {
  std::vector<uint8_t> t(0x10 + 20 * regions.size(), 0);
  amdcoretest::DiscoveryBuilder::put32(t, 0, hardware::amd_core::kMemReservedSignature);
  amdcoretest::DiscoveryBuilder::put32(t, 4, hardware::amd_core::kMemReservedVersion);
  amdcoretest::DiscoveryBuilder::put32(t, 8, static_cast<uint32_t>(t.size()));
  amdcoretest::DiscoveryBuilder::put32(t, 0x0C, static_cast<uint32_t>(regions.size()));
  for (size_t i = 0; i < regions.size(); ++i) {
    const size_t at = 0x10 + 20 * i;
    amdcoretest::DiscoveryBuilder::put32(t, at, regions[i].id);
    amdcoretest::DiscoveryBuilder::put64(t, at + 4, regions[i].size);
    amdcoretest::DiscoveryBuilder::put64(t, at + 12, regions[i].start);
  }
  return t;
}

// The IP versions of section 1 and the made-up bases of FakeNavi4xGpu, as a discovery binary. `gc` is the graphics core version;
// `reserved` an optional reserved-memory table (make_navi4x_reserved).
inline std::vector<uint8_t> make_navi4x_discovery(uint8_t gc_minor_revision = 1, uint8_t gc_major = 12, bool with_mp1 = true,
                                                  const std::vector<uint8_t>& reserved = {}) {
  using hardware::amd_core::Ip;
  using hardware::amd_core::kIpHardwareId;
  const auto hw = [](Ip ip) { return kIpHardwareId[static_cast<uint32_t>(ip)]; };
  amdcoretest::DiscoveryBuilder b;
  amdcoretest::DiscoveryBuilder::Die die;
  die.id = 0;
  const hardware::amd_navi4x::SegmentBases fake = fake_navi4x_bases();
  const auto bases = [&](hardware::amd_navi4x::reg::Block block) {
    std::vector<uint64_t> out;
    const uint32_t i = static_cast<uint32_t>(block);
    for (uint32_t s = 0; s < fake.count[i]; ++s) out.push_back(fake.base[i][s]);
    return out;
  };
  using hardware::amd_navi4x::reg::Block;
  die.ips.push_back({hw(Ip::kGc), 0, gc_major, 0, gc_minor_revision, 0, bases(Block::kGc)});
  die.ips.push_back({hw(Ip::kMmhub), 0, 4, 1, 0, 0, bases(Block::kMmhub)});
  die.ips.push_back({hw(Ip::kAthub), 0, 4, 1, 0, 0, bases(Block::kAthub)});
  die.ips.push_back({hw(Ip::kOsssys), 0, 7, 0, 0, 0, bases(Block::kOsssys)});
  die.ips.push_back({hw(Ip::kNbio), 0, 6, 3, 1, 0, bases(Block::kNbio)});
  die.ips.push_back({hw(Ip::kHdp), 0, 7, 0, 0, 0, bases(Block::kHdp)});
  die.ips.push_back({hw(Ip::kLsdma), 0, 7, 0, 0, 0, bases(Block::kLsdma)});
  die.ips.push_back({hw(Ip::kSmuio), 0, 14, 0, 2, 0, bases(Block::kSmuio)});
  die.ips.push_back({hw(Ip::kMp0), 0, 14, 0, 3, 0, bases(Block::kMp0)});
  if (with_mp1) die.ips.push_back({hw(Ip::kMp1), 0, 14, 0, 3, 0, bases(Block::kMp1)});
  die.ips.push_back({hw(Ip::kPcie), 0, 6, 1, 0, 0, bases(Block::kPcie)});
  die.ips.push_back({hw(Ip::kSdma0), 0, 7, 0, 1, 0, {0x1260, 0xA000}});
  die.ips.push_back({hw(Ip::kSdma1), 0, 7, 0, 1, 0, {0x1260, 0xA000}});
  die.ips.push_back({hw(Ip::kVcn), 0, 5, 0, 0, 0, {0x7800, 0x7E00}});
  die.ips.push_back({hw(Ip::kDce), 0, 4, 0, 1, 0, {0x0012, 0x00C0}});
  b.dies.push_back(die);
  // GC table v1.1: 4 shader engines, 4 WGPs (8 CUs) per array, 4 backends per engine, 16 GL2C, 2 arrays per engine, wave 32.
  b.gc = amdcoretest::DiscoveryBuilder::gc_table(1, 1, 100,
                                                 {{0x0C, 4}, {0x10, 4}, {0x14, 0}, {0x18, 4}, {0x1C, 16}, {0x20, 1536}, {0x38, 32},
                                                  {0x3C, 16}, {0x40, 32}, {0x44, 64}, {0x48, 1}, {0x4C, 2}});
  b.reserved = reserved;
  return b.build();
}

// The whole card: PCI function, register BAR model, doorbells, aperture, video memory beyond it, time, allocator-independent services.
class FakeNavi4xBoard {
 public:
  static constexpr uint64_t kRegisterBase = 0xF0000000ull, kDoorbellBase = 0xE0000000ull, kApertureBase = 0x4000000000ull;
  static constexpr uint64_t kWordMmIndex = 0x0000, kWordMmData = 0x0001, kWordMmIndexHi = 0x0006;
  static constexpr uint64_t kWordMemsize = 0x0DE3, kWordPspBoot = 0x16061;

  explicit FakeNavi4xBoard(uint16_t device = 0x7550, uint8_t revision = 0xC0, uint64_t aperture_bytes = 16ull << 20,
                           uint32_t vram_mib = 16384)
      : pci(device, revision), doorbells("bar2", 0x1000), aperture(aperture_bytes) {
    pci.set_bar(0, {kApertureBase, aperture_bytes, true, true});
    pci.set_bar(2, {kDoorbellBase, 2ull << 20, true, true});
    pci.set_bar(5, {kRegisterBase, 1ull << 20, false, false});
    spaces.windows = {{kRegisterBase, &gpu.regs}, {kDoorbellBase, &doorbells}, {kApertureBase, &aperture}};
    gpu.regs.poke(kWordPspBoot * 4, 0x80000000u);
    gpu.regs.poke(kWordMemsize * 4, vram_mib);
    vram_bytes_ = uint64_t{vram_mib} << 20;
    gpu.regs.define(kWordMmIndex * 4);
    gpu.regs.define(kWordMmIndexHi * 4);
    gpu.regs.define(kWordMmData * 4)
        .on_read([this](uint64_t) -> uint64_t {
          const uint64_t offset = mm_offset();
          std::lock_guard<std::mutex> guard(vram_mutex_);
          ++mm_reads;
          auto found = vram_words_.find(offset);
          return found == vram_words_.end() ? 0 : found->second;
        })
        .on_write([this](uint64_t value) {
          const uint64_t offset = mm_offset();
          std::lock_guard<std::mutex> guard(vram_mutex_);
          ++mm_writes;
          vram_words_[offset] = static_cast<uint32_t>(value);
        });
    // Silicon revision 1 in STRAP_ATI_REV_ID_DEV0_F0 [27:24].
    gpu.regs.poke(gpu.at(hardware::amd_navi4x::reg::kRccStrap0RccDev0Epf0Strap0), 0x01000000u | device);
  }

  // Puts `bytes` at VRAM `offset`: in the aperture where it lies inside it, beyond it through the MM_INDEX model.
  void put_vram(uint64_t offset, const std::vector<uint8_t>& bytes) {
    for (uint64_t i = 0; i < bytes.size(); i += 4) {
      uint32_t word = 0;
      for (uint64_t k = 0; k < 4 && i + k < bytes.size(); ++k) word |= uint32_t{bytes[i + k]} << (8 * k);
      const uint64_t at = offset + i;
      if (at + 4 <= aperture.length()) {
        aperture.write(at, 4, word);
      } else {
        std::lock_guard<std::mutex> guard(vram_mutex_);
        vram_words_[at] = word;
      }
    }
  }
  // A word beyond the aperture as the MM_INDEX model holds it (0 where nothing was written).
  uint32_t peek_vram_word(uint64_t offset) {
    std::lock_guard<std::mutex> guard(vram_mutex_);
    auto found = vram_words_.find(offset);
    return found == vram_words_.end() ? 0 : found->second;
  }
  // The discovery binary at the default place, 64 KiB below the top of video memory.
  void put_discovery(const std::vector<uint8_t>& binary) { put_vram(vram_bytes_ - 0x10000, binary); }

  hardware::driver::DriverServices services(allocators::IAllocator& allocator) {
    hardware::driver::DriverServices s;
    s.allocator = &allocator;
    s.time = &gpu.time;
    s.pci = &pci;
    s.register_spaces = &spaces;
    return s;
  }
  hardware::driver::DriverBindContext context(allocators::IAllocator& allocator, uint32_t match_index = 0) {
    hardware::driver::DriverBindContext c;
    c.services = services(allocator);
    c.pci_device = pci.info;
    c.match_index = match_index;
    return c;
  }

  FakeNavi4xGpu gpu;
  FakeNavi4xPci pci;
  RegisterModel doorbells;
  FakeNavi4xVram aperture;
  FakeNavi4xSpaces spaces;
  uint64_t mm_reads = 0, mm_writes = 0;

 private:
  uint64_t mm_offset() { return (gpu.regs.peek(kWordMmIndex * 4) & 0x7FFFFFFFu) | (gpu.regs.peek(kWordMmIndexHi * 4) << 31); }

  std::mutex vram_mutex_;
  std::map<uint64_t, uint32_t> vram_words_;
  uint64_t vram_bytes_ = 0;
};

}  // namespace drivertest
