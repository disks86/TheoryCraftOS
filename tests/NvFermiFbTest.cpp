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

// NvFermiFb against register models, written from NVC0Fermi.md 4.1, 5.4, 5.5, 9.2, 9.5, 9.6, 9.8 and 9.9: the BAR layout and the BAR
// sizing through a model of configuration space; partitions and VRAM size for equal, mixed and GF108 boards, worked out by hand; the
// memory type from a hand-built VBIOS M0203 table with every truncated prefix and every bit flip of it; the MMU control writes; the TLB
// invalidate and the double BAR flush as exact write sequences with their timeouts; the 48 GDDR5 training patterns and the training
// command's per-FBPA wait; and both DMA-object forms word by word.
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace nvmf = hardware::nv_memfifo;
namespace nv_vbios = hardware::nv_vbios;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

// ---- B1 ----

// Configuration space of one function with three memory BARs. A BAR keeps the bits its size leaves writable.
class FakePci final : public hardware::IPciBus {
 public:
  struct Bar {
    uint64_t base, bytes;
    bool is64, prefetch;
  };
  explicit FakePci(std::vector<Bar> bars) : bars_(std::move(bars)) {
    config_[1] = 0x00100007;   // status capabilities, command: I/O, memory, bus master
    uint32_t slot = 4;
    for (const Bar& b : bars_) {
      const uint32_t type = (b.is64 ? 4u : 0u) | (b.prefetch ? 8u : 0u);
      config_[slot] = static_cast<uint32_t>(b.base) | type;
      masks_[slot] = ~static_cast<uint32_t>(b.bytes - 1) & ~0xfu;
      types_[slot] = type;
      if (b.is64) {
        config_[slot + 1] = static_cast<uint32_t>(b.base >> 32);
        masks_[slot + 1] = static_cast<uint32_t>(~(b.bytes - 1) >> 32);
        ++slot;
      }
      ++slot;
    }
  }
  const char* name() const override { return "fake pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, hardware::PciDeviceInfo*) const override { return false; }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override { return dead ? 0xffffffffu : config_[offset / 4]; }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    const uint32_t i = offset / 4;
    writes.push_back({offset, value});
    if (i >= 4 && i < 10) {
      config_[i] = (value & masks_[i]) | types_[i];
      if (offset == 0x10 && (config_[1] & 2) != 0) decode_violation = true;   // sized while decoding
    } else if (i == 1) {
      config_[1] = (config_[1] & 0xffff0000u) | (value & 0xffff);
    }
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }

  bool dead = false;
  mutable bool decode_violation = false;
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes;
  uint32_t config(uint16_t offset) const { return config_[offset / 4]; }
  void set_config(uint16_t offset, uint32_t value) { config_[offset / 4] = value; }

 private:
  std::vector<Bar> bars_;
  mutable uint32_t config_[64] = {};
  uint32_t masks_[64] = {};
  uint32_t types_[64] = {};
};

void bars() {
  const hardware::PciAddress at{1, 0, 0};
  {
    // BAR1 64-bit: the instance BAR is index 3.
    FakePci pci({{0xf6000000, 16u << 20, false, false}, {0xe0000000, 256u << 20, true, true}, {0xf0000000, 32u << 20, true, true}});
    NvFermiBarLayout l;
    CHECK(nvf_size_bars(pci, at, &l) == NvFermiStatus::Ok);
    CHECK(l.bar0.base == 0xf6000000 && l.bar0.bytes == 16u << 20 && !l.bar0.is_64bit);
    CHECK(l.bar1.base == 0xe0000000 && l.bar1.bytes == 256u << 20 && l.bar1.is_64bit && l.bar1.prefetchable);
    CHECK(l.bar2.base == 0xf0000000 && l.bar2.bytes == 32u << 20 && l.bar2_index == 3);
    CHECK(!pci.decode_violation);
    // Every BAR and the command register are as before.
    CHECK(pci.config(0x10) == 0xf6000000 && pci.config(0x14) == 0xe000000c && pci.config(0x18) == 0 && pci.config(0x1c) == 0xf000000c);
    CHECK(pci.config(0x04) == 0x00100007);
    CHECK(pci.writes.front().first == 0x04 && pci.writes.front().second == 0x0005);   // decoding off first
    CHECK(pci.writes.back().first == 0x04 && pci.writes.back().second == 0x0007);     // and back on last
  }
  {
    // BAR1 32-bit: the instance BAR is index 2.
    FakePci pci({{0xf6000000, 16u << 20, false, false}, {0xe0000000, 128u << 20, false, true}, {0xf4000000, 16u << 20, false, true}});
    NvFermiBarLayout l;
    CHECK(nvf_size_bars(pci, at, &l) == NvFermiStatus::Ok && l.bar2_index == 2 && l.bar1.bytes == 128u << 20 && l.bar2.bytes == 16u << 20);
  }
  {
    FakePci pci({{0xf6000000, 8u << 20, false, false}, {0xe0000000, 128u << 20, false, true}, {0xf4000000, 16u << 20, false, true}});
    NvFermiBarLayout l;
    CHECK(nvf_size_bars(pci, at, &l) == NvFermiStatus::BadArgument);   // BAR0 below 16 MiB
    CHECK(pci.config(0x04) == 0x00100007);                             // decoding restored
  }
  {
    FakePci pci({{0xf6000000, 16u << 20, false, false}, {0xe0000000, 32u << 20, false, true}, {0xf4000000, 16u << 20, false, true}});
    NvFermiBarLayout l;
    CHECK(nvf_size_bars(pci, at, &l) == NvFermiStatus::BadArgument);   // BAR1 below 64 MiB
  }
  {
    FakePci pci({{0xf6000000, 16u << 20, false, false}, {0xe0000000, 128u << 20, false, true}, {0xf4000000, 16u << 20, false, true}});
    pci.set_config(0x18, 0xe001);   // an I/O BAR where the instance BAR must be
    NvFermiBarLayout l;
    CHECK(nvf_size_bars(pci, at, &l) == NvFermiStatus::DeviceError && pci.config(0x04) == 0x00100007);
    pci.dead = true;
    CHECK(nvf_size_bars(pci, at, &l) == NvFermiStatus::NoDevice);
  }
  {
    FakePci pci({{0xf6000000, 16u << 20, false, false}, {0xe0000000, 128u << 20, false, true}});   // no third BAR
    NvFermiBarLayout l;
    CHECK(nvf_size_bars(pci, at, &l) == NvFermiStatus::DeviceError);
  }
  // nvf_bar_layout's rules directly.
  NvFermiBarLayout l;
  const NvFermiBarInfo b0{0xf6000000, 16u << 20, false, false}, b1{0xe0000000, 64u << 20, true, true}, b2{0xf0000000, 1u << 20, false, true};
  CHECK(nvf_bar_layout(b0, b1, b2, &l) == NvFermiStatus::Ok && l.bar2_index == 3);
  CHECK(nvf_bar_layout(NvFermiBarInfo{0xf6000000, 16u << 20, true, false}, b1, b2, &l) == NvFermiStatus::BadArgument);   // 64-bit BAR0
  CHECK(nvf_bar_layout(NvFermiBarInfo{0xf6100000, 16u << 20, false, false}, b1, b2, &l) == NvFermiStatus::BadArgument);   // misaligned
  CHECK(nvf_bar_layout(b0, NvFermiBarInfo{0xe0000000, 96u << 20, true, true}, b2, &l) == NvFermiStatus::BadArgument);     // not a power of 2
  CHECK(nvf_bar_layout(b0, NvFermiBarInfo{0, 128ull << 30, true, true}, b2, &l) == NvFermiStatus::BadArgument);           // above 64 GiB
  CHECK(nvf_bar_layout(b0, b1, NvFermiBarInfo{0xf0000000, 512u << 10, false, true}, &l) == NvFermiStatus::BadArgument);   // below 1 MiB
}

// ---- E1 ----

void framebuffer() {
  {
    // GF100: six partitions of 256 MiB, partition 2 disabled: 1280 MiB, one heap from 256 KiB to 1 MiB below the end.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, 6);
    bar0.poke(0x022554, 1u << 2);
    for (uint32_t p = 0; p < 6; ++p) bar0.poke(0x11020c + p * 0x1000, 256);
    bar0.poke(0x101000, 0x14);   // ramcfg strap 5
    NvFermiFb fb;
    CHECK(nvf_fb_detect(nvfermitest::chip(0xc0), bar0, &fb) == NvFermiStatus::Ok);
    CHECK(fb.vram.size == 1280ull << 20 && fb.vram.fbps == 5 && fb.vram.ltcs == 5 && !fb.vram.mixed);
    CHECK(fb.vram.heap_count == 1 && fb.vram.heaps[0].start == 0x40000 && fb.vram.heaps[0].end() == (1280ull << 20) - 0x100000);
    CHECK(fb.vram.ram_strap == 5 && fb.vram.type == nvmf::NvMemFifoRamType::FromVbios);
    CHECK(fb.fbpa_count == 6 && fb.fbpa_enabled == 0x3b);
    CHECK(bar0.read_count(0x11020c + 2 * 0x1000) == 0);   // a disabled partition's size is never read
    CHECK(bar0.writes().empty());
  }
  {
    // GF114, mixed: 512, 512, 256, 256 MiB. common = 256 MiB per LTC, four LTCs: the lower 1 GiB is interleaved; the other 512 MiB are
    // at 256 MiB + 8 GiB, less the last 1 MiB, neither compressible nor scanout.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, 4);
    const uint32_t sizes[4] = {512, 512, 256, 256};
    for (uint32_t p = 0; p < 4; ++p) bar0.poke(0x11020c + p * 0x1000, sizes[p]);
    NvFermiFb fb;
    CHECK(nvf_fb_detect(nvfermitest::chip(0xcf), bar0, &fb) == NvFermiStatus::Ok);
    CHECK(fb.vram.size == 1536ull << 20 && fb.vram.mixed && fb.vram.lower == 1ull << 30 && fb.vram.heap_count == 2);
    CHECK(fb.vram.heaps[0].start == 0x40000 && fb.vram.heaps[0].end() == 1ull << 30 && fb.vram.heaps[0].compressible);
    CHECK(fb.vram.heaps[1].start == 0x200000000ull + (256ull << 20));
    CHECK(fb.vram.heaps[1].bytes == (512ull << 20) - 0x100000 && !fb.vram.heaps[1].compressible && !fb.vram.heaps[1].scanout);
  }
  {
    // GF108: one partition of two FBPAs (0x02243c = 2) of 512 MiB each; FBPA 1 disabled leaves 512 MiB and FBPA 0 for the training wait.
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, 1);
    bar0.poke(0x02243c, 2);
    bar0.poke(0x11020c, 512);
    bar0.poke(0x11120c, 512);
    NvFermiFb fb;
    CHECK(nvf_fb_detect(nvfermitest::chip(0xc1), bar0, &fb) == NvFermiStatus::Ok);
    CHECK(fb.vram.size == 1ull << 30 && fb.vram.ltcs == 1 && fb.fbpa_count == 2 && fb.fbpa_enabled == 3);
    bar0.poke(0x022554, 2);
    CHECK(nvf_fb_detect(nvfermitest::chip(0xc1), bar0, &fb) == NvFermiStatus::Ok);
    CHECK(fb.vram.size == 512ull << 20 && fb.fbpa_enabled == 1);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x022438, 2);
    NvFermiFb fb;
    CHECK(nvf_fb_detect(nvfermitest::chip(0xc0), bar0, &fb) == NvFermiStatus::DeviceError);   // no memory anywhere
    bar0.poke(0x022438, 0);
    CHECK(nvf_fb_detect(nvfermitest::chip(0xc0), bar0, &fb) == NvFermiStatus::DeviceError);
    bar0.poke(0x022438, 2);
    bar0.poke(0x11020c, 64);
    bar0.poke(0x022554, 3);
    CHECK(nvf_fb_detect(nvfermitest::chip(0xc0), bar0, &fb) == NvFermiStatus::DeviceError);   // every partition disabled
    bar0.set_dead(true);
    CHECK(nvf_fb_detect(nvfermitest::chip(0xc0), bar0, &fb) == NvFermiStatus::NoDevice);
  }
}

// ---- E2 ----

// A 1 KiB ROM: one image with a PCIR, and an M0203 table at 0x100 (version 0x10, 6-byte header, 3-byte entries).
std::vector<uint8_t> make_rom(const std::vector<std::pair<uint8_t, uint8_t>>& entries) {
  std::vector<uint8_t> rom(1024, 0);
  rom[0] = 0x55;
  rom[1] = 0xaa;
  rom[0x18] = 0x40;
  rom[0x40] = 'P', rom[0x41] = 'C', rom[0x42] = 'I', rom[0x43] = 'R';
  rom[0x44] = 0xde, rom[0x45] = 0x10;
  rom[0x4a] = 0x18;
  rom[0x50] = 2;         // two 512-byte units
  rom[0x55] = 0x80;      // last image
  rom[0x100] = 0x10;
  rom[0x101] = 6;
  rom[0x102] = 3;
  rom[0x103] = static_cast<uint8_t>(entries.size());
  rom[0x104] = 0;
  for (size_t i = 0; i < entries.size(); ++i) {
    rom[0x106 + 3 * i] = entries[i].first;
    rom[0x107 + 3 * i] = entries[i].second;
  }
  return rom;
}

nv_vbios::NvVbiosMemoryToken token_at(uint16_t m0203) {
  nv_vbios::NvVbiosMemoryToken t;
  t.version = 2;
  t.length = 7;
  t.m0203 = m0203;
  return t;
}

void ram_type() {
  // Strap 5 -> the entry with strap 5: GDDR5, ramcfg group 2. A skip entry (type 0xf) with the same strap comes first and is passed over.
  const std::vector<uint8_t> rom_bytes = make_rom({{0x5f, 0x07}, {0x10, 0x01}, {0x53, 0x02}, {0x61, 0x03}});
  nv_vbios::NvVbiosRom rom;
  CHECK(rom.open(ConstByteView(rom_bytes.data(), rom_bytes.size())) == nv_vbios::NvVbiosRomStatus::Ok);
  const nv_vbios::NvVbiosMemoryToken token = token_at(0x100);
  NvFermiRamInfo info;
  CHECK(nvf_ram_info(rom, &token, 0x14, &info) == NvFermiStatus::Ok);
  CHECK(info.type == NvFermiRamType::Gddr5 && info.strap == 5 && info.ramcfg == 2);
  CHECK(nvf_ram_info(rom, &token, 0x04, &info) == NvFermiStatus::Ok && info.type == NvFermiRamType::Ddr2 && info.ramcfg == 1);
  CHECK(nvf_ram_info(rom, &token, 0x18, &info) == NvFermiStatus::Ok && info.type == NvFermiRamType::Ddr3 && info.ramcfg == 3);
  CHECK(nvf_ram_info(rom, &token, 0x3c, &info) == NvFermiStatus::DeviceError);   // no entry for strap 15
  CHECK(nvf_ram_info(rom, nullptr, 0x14, &info) == NvFermiStatus::DeviceError);
  nv_vbios::NvVbiosMemoryToken v1 = token;
  v1.version = 1;
  CHECK(nvf_ram_info(rom, &v1, 0x14, &info) == NvFermiStatus::DeviceError);   // no M0203 lookup in a version 1 token
  CHECK(std::string(nvf_ram_type_name(NvFermiRamType::Gddr3)) == "GDDR3");
  {
    const std::vector<uint8_t> gddr6 = make_rom({{0x59, 0x00}});
    nv_vbios::NvVbiosRom r;
    CHECK(r.open(ConstByteView(gddr6.data(), gddr6.size())) == nv_vbios::NvVbiosRomStatus::Ok);
    CHECK(nvf_ram_info(r, &token, 0x14, &info) == NvFermiStatus::DeviceError);   // GDDR6 on a Fermi board: refused
  }
  // Every truncated prefix that still opens, and every bit flip of the table: never a crash; an Ok answer is one of the four types.
  for (size_t n = 0x58; n < 0x112; ++n) {
    nv_vbios::NvVbiosRom r;
    if (r.open(ConstByteView(rom_bytes.data(), n)) != nv_vbios::NvVbiosRomStatus::Ok) continue;
    const NvFermiStatus st = nvf_ram_info(r, &token, 0x14, &info);
    CHECK(st == NvFermiStatus::Ok || st == NvFermiStatus::DeviceError);
    if (n < 0x10e) CHECK(st == NvFermiStatus::DeviceError);   // the GDDR5 entry ends at 0x10e
  }
  for (size_t byte = 0x100; byte < 0x112; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = rom_bytes;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      nv_vbios::NvVbiosRom r;
      CHECK(r.open(ConstByteView(flipped.data(), flipped.size())) == nv_vbios::NvVbiosRomStatus::Ok);
      const NvFermiStatus st = nvf_ram_info(r, &token, 0x14, &info);
      CHECK(st == NvFermiStatus::Ok || st == NvFermiStatus::DeviceError);
      if (st == NvFermiStatus::Ok) CHECK(static_cast<uint8_t>(info.type) <= static_cast<uint8_t>(NvFermiRamType::Gddr5) && info.strap == 5);
    }
  }
}

// ---- E3, E6 ----

void mmu() {
  {
    RegisterModel bar0("bar0", kBar0);
    bar0.poke(0x100c80, 0x00ff8001);   // 64 KiB selected by the VBIOS
    CHECK(nvf_mmu_init(nvfermitest::chip(0xc0), bar0, false, 0x12345000) == NvFermiStatus::Ok);
    CHECK(bar0.peek(0x100c80) == 0x00ff8000);
    CHECK(bar0.writes_to(0x100c10) == std::vector<uint64_t>{0x123450});
    CHECK(nvf_mmu_init(nvfermitest::chip(0xc0), bar0, true, 0x12345000) == NvFermiStatus::Ok && bar0.peek(0x100c80) == 0x00ff8001);
    const uint64_t writes = bar0.write_count();
    CHECK(nvf_mmu_init(nvfermitest::chip(0xc0), bar0, true, 0x12345800) == NvFermiStatus::BadArgument);   // not 4 KiB aligned
    CHECK(nvf_mmu_init(nvfermitest::chip(0xc0), bar0, true, 1ull << 40) == NvFermiStatus::BadArgument);
    CHECK(nvf_mmu_init(nvfermitest::chip(0xc0), bar0, true, 0) == NvFermiStatus::BadArgument);
    CHECK(bar0.write_count() == writes);
    bar0.set_dead(true);
    CHECK(nvf_mmu_init(nvfermitest::chip(0xc0), bar0, true, 0x1000) == NvFermiStatus::NoDevice);
    CHECK(nvf_mmu_debug_bytes(false) == 0x20000 && nvf_mmu_debug_bytes(true) == 0x10000);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.poke(0x100c80, 0x00ff8000);
    // A VRAM page directory at 0x2340000: 0x100cb8 = (pd >> 12) << 4 | 0, 0x100cbc = 0x80000001.
    CHECK(nvf_tlb_invalidate(nvfermitest::chip(0xc0), bar0, time, nvmf::NvMemFifoAperture::Vram, 0x2340000, NvFermiTlbScope::Space) ==
          NvFermiStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x100cb8, 0x23400}, {0x100cbc, 0x80000001}}));
    bar0.clear_log();
    // A BAR space in coherent system memory: aperture 2, hub only.
    CHECK(nvf_tlb_invalidate(nvfermitest::chip(0xc0), bar0, time, nvmf::NvMemFifoAperture::SystemCoherent, 0x7f000000,
                             NvFermiTlbScope::BarSpace) == NvFermiStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x100cb8, 0x7f0002}, {0x100cbc, 0x80000005}}));
    bar0.clear_log();
    CHECK(nvf_tlb_invalidate(nvfermitest::chip(0xc0), bar0, time, nvmf::NvMemFifoAperture::SystemNonCoherent, 0, NvFermiTlbScope::AllSpaces) ==
          NvFermiStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x100cbc, 0x80000003}}));
    bar0.clear_log();
    CHECK(nvf_tlb_invalidate(nvfermitest::chip(0xc0), bar0, time, nvmf::NvMemFifoAperture::Vram, 0x2340800, NvFermiTlbScope::Space) ==
          NvFermiStatus::BadArgument);
    CHECK(nvf_tlb_invalidate(nvfermitest::chip(0xc0), bar0, time, nvmf::NvMemFifoAperture::Peer, 0x2340000, NvFermiTlbScope::Space) ==
          NvFermiStatus::BadArgument);
    CHECK(bar0.writes().empty());
    // No room in the queue: 2 s, nothing written. Never done: Timeout after the trigger.
    bar0.poke(0x100c80, 0x00008000);
    const uint64_t before = time.now_us();
    CHECK(nvf_tlb_invalidate(nvfermitest::chip(0xc0), bar0, time, nvmf::NvMemFifoAperture::Vram, 0x1000, NvFermiTlbScope::Space) ==
          NvFermiStatus::Timeout);
    CHECK(time.now_us() - before >= 2'000'000 && bar0.writes().empty());
    bar0.poke(0x100c80, 0x00ff0000);
    CHECK(nvf_tlb_invalidate(nvfermitest::chip(0xc0), bar0, time, nvmf::NvMemFifoAperture::Vram, 0x1000, NvFermiTlbScope::Space) ==
          NvFermiStatus::Timeout);
    CHECK(bar0.writes_to(0x100cbc).size() == 1);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    CHECK(nvf_bar_write_flush(bar0, time) == NvFermiStatus::Ok);
    CHECK(bar0.wrote_exactly({{0x070000, 1}, {0x070000, 1}}));   // twice (9.5)
    bar0.define(0x070000).on_write([&](uint64_t) { bar0.poke(0x070000, 3); });
    bar0.clear_log();
    CHECK(nvf_bar_write_flush(bar0, time) == NvFermiStatus::Timeout);
    CHECK(bar0.writes_to(0x070000).size() == 1);   // the second flush is not started after a timeout
    bar0.set_dead(true);
    CHECK(nvf_bar_write_flush(bar0, time) == NvFermiStatus::NoDevice);
  }
}

// ---- E11 ----

void gddr5() {
  RegisterModel bar0("bar0", kBar0);
  nvf_gddr5_load_patterns(bar0);
  const std::vector<RegisterModel::Write> all = bar0.writes();
  CHECK(all.size() == 48u * 10);
  // Index 0x0e: i % 12 = 2: train0 0x55, train1 0x55555555.
  const std::vector<RegisterModel::Write> want = {
      {0x10f968, 0xe00}, {0x10f96c, 0xe00}, {0x10f920, 0x155}, {0x10f924, 0x155}, {0x10f918, 0x55555555},
      {0x10f91c, 0x55555555}, {0x10f920, 0x55}, {0x10f924, 0x55}, {0x10f918, 0x55555555}, {0x10f91c, 0x55555555}};
  bool slice = true;
  for (size_t i = 0; i < want.size(); ++i) slice = slice && all[0x0e * 10 + i].offset == want[i].offset && all[0x0e * 10 + i].value == want[i].value;
  CHECK(slice);
  // The last index 0x2f: i % 12 = 11: train0 0x00, train1 0xffff0000.
  CHECK(all[0x2f * 10].value == 0x2f00 && all[0x2f * 10 + 2].value == 0x100 && all[0x2f * 10 + 4].value == 0xffff0000);
  CHECK(all.back().offset == 0x10f91c && all.back().value == 0xffff0000);

  FakeDriverTime time;
  RegisterModel t("bar0", kBar0);
  CHECK(nvf_gddr5_train(t, time, 0x00000123, 0) == NvFermiStatus::Ok);   // no wait without bit 31
  CHECK(t.wrote_exactly({{0x10f910, 0x123}, {0x10f914, 0x123}}) && t.accesses().size() == 2);
  t.clear_log();
  // FBPAs 0 and 2: status 0x110974 and 0x112974; FBPA 2 finishes after two reads.
  t.define(0x112974).script({0x3, 0x1, 0x0});
  CHECK(nvf_gddr5_train(t, time, 0x80000004, 0x5) == NvFermiStatus::Ok);
  CHECK(t.read_count(0x110974) == 1 && t.read_count(0x112974) == 3 && t.read_count(0x111974) == 0);
  t.poke(0x110974, 0x2);
  const uint64_t before = time.now_us();
  CHECK(nvf_gddr5_train(t, time, 0x80000004, 0x1) == NvFermiStatus::Timeout);
  CHECK(time.now_us() - before >= 500 && time.now_us() - before < 1000);
  CHECK(nvf_gddr5_train(t, time, 0x80000004, 0) == NvFermiStatus::BadArgument);

  uint32_t count = 0, enabled = 0;
  RegisterModel f("bar0", kBar0);
  f.poke(0x022438, 4);
  f.poke(0x022554, 0x2);
  CHECK(nvf_fb_enabled_fbpas(nvfermitest::chip(0xc4), f, &count, &enabled) == NvFermiStatus::Ok && count == 4 && enabled == 0xd);
  f.poke(0x022554, 0xf);
  CHECK(nvf_fb_enabled_fbpas(nvfermitest::chip(0xc4), f, &count, &enabled) == NvFermiStatus::DeviceError);
}

// ---- E9 ----

uint32_t word(const uint8_t* b, uint32_t i) { return b[4 * i] | b[4 * i + 1] << 8 | b[4 * i + 2] << 16 | uint32_t{b[4 * i + 3]} << 24; }

void dma_objects() {
  uint8_t bytes[24];
  const ByteView out(bytes, sizeof(bytes));
  const NvFermiChip gf100 = nvfermitest::chip(0xc0);
  {
    // VRAM read/write, user, pitch, [0x1_2345_6000, 0x1_2345_6fff], class 0x003d: flags0 = 0x3d | 0 << 22 | 1 << 20 | 0x10000 | 0x80000.
    NvFermiDmaObject o;
    o.target = NvFermiDmaTarget::Vram;
    o.access = NvFermiDmaAccess::ReadWrite;
    o.priv = NvFermiDmaPriv::User;
    o.kind = 0;
    o.start = 0x123456000ull;
    o.limit = 0x123456fffull;
    CHECK(nvf_dma_object(gf100, o, out));
    CHECK(word(bytes, 0) == 0x0019003d && word(bytes, 1) == 0x23456fff && word(bytes, 2) == 0x23456000);
    CHECK(word(bytes, 3) == 0x01000001 && word(bytes, 4) == 0 && word(bytes, 5) == 0x00020000);
    o.explicit_arguments = true;
    o.target = NvFermiDmaTarget::SystemNonCoherent;
    o.access = NvFermiDmaAccess::ReadOnly;
    o.priv = NvFermiDmaPriv::Supervisor;
    o.kind = 0xff;
    o.cls = 0x0002;
    CHECK(nvf_dma_object(gf100, o, out));
    CHECK(word(bytes, 0) == (0x0002u | 0xffu << 22 | 2u << 20 | 0x30000u | 0x40000u) && word(bytes, 5) == 0);
  }
  {
    // The VM target: every field from the VM; flags5 0.
    NvFermiDmaObject o;
    o.start = 0;
    o.limit = (1ull << 40) - 1;
    CHECK(nvf_dma_object(gf100, o, out));
    CHECK(word(bytes, 0) == (0x3du | 0xffu << 22) && word(bytes, 1) == 0xffffffff && word(bytes, 3) == 0xff000000 && word(bytes, 5) == 0);
    o.limit = 1ull << 40;
    CHECK(!nvf_dma_object(gf100, o, out));
    NvFermiDmaObject p;
    p.target = NvFermiDmaTarget::Vram;   // a physical target needs access and privilege
    CHECK(!nvf_dma_object(gf100, p, out));
    p.access = NvFermiDmaAccess::ReadWrite;
    CHECK(!nvf_dma_object(gf100, p, out));
    p.priv = NvFermiDmaPriv::User;
    p.start = 0x2000;
    p.limit = 0x1fff;
    CHECK(!nvf_dma_object(gf100, p, out));   // start after limit
    p.limit = 0x2fff;
    CHECK(!nvf_dma_object(gf100, p, ByteView(bytes, 20)));   // short view
  }
  for (uint16_t chipset : {uint16_t{0xd7}, uint16_t{0xd9}}) {
    // gf119 form on GF117 and GF119: (kind << 20) | (page << 6) | 9, start >> 8, limit >> 8.
    const NvFermiChip c = nvfermitest::chip(chipset);
    NvFermiDmaObject o;
    o.target = NvFermiDmaTarget::Vram;
    o.kind = 0xfe;
    o.small_pages = false;
    o.start = 0x10000000;
    o.limit = 0x1fffffff;
    CHECK(nvf_dma_object(c, o, out));
    CHECK(word(bytes, 0) == (0xfeu << 20 | 9u) && word(bytes, 1) == 0x100000 && word(bytes, 2) == 0x1fffff);
    CHECK(word(bytes, 3) == 0 && word(bytes, 4) == 0 && word(bytes, 5) == 0);
    o.small_pages = true;
    CHECK(nvf_dma_object(c, o, out) && word(bytes, 0) == (0xfeu << 20 | 1u << 6 | 9u));
    o.start = 0x10000080;
    CHECK(!nvf_dma_object(c, o, out));   // not 256-byte aligned
    o.start = 0x10000000;
    o.target = NvFermiDmaTarget::SystemCoherent;
    CHECK(!nvf_dma_object(c, o, out));   // the form has no system-memory target
    o.target = NvFermiDmaTarget::Vm;
    CHECK(!nvf_dma_object(c, o, out));
  }
}

void statuses() {
  CHECK(nvf_status_of(nvmf::NvMemFifoWait::Ok) == NvFermiStatus::Ok);
  CHECK(nvf_status_of(nvmf::NvMemFifoWait::Timeout) == NvFermiStatus::Timeout);
  CHECK(nvf_status_of(nvmf::NvMemFifoWait::NoDevice) == NvFermiStatus::NoDevice);
  CHECK(nvf_status_of(nvmf::NvMemFifoWait::BadArgument) == NvFermiStatus::BadArgument);
  CHECK(nvf_status_of(nvmf::NvMemFifoWait::Unsupported) == NvFermiStatus::Unsupported);
  for (uint16_t chipset : {0xc0, 0xc1, 0xc3, 0xc4, 0xc8, 0xce, 0xcf, 0xd7, 0xd9}) {
    nvmf::NvMemFifoChip mc;
    CHECK(nvf_memfifo_chip(nvfermitest::chip(chipset), &mc) && mc.mmu == nvmf::NvMemFifoMmuFormat::Gf100);
  }
}

}  // namespace

int main() {
  bars();
  framebuffer();
  ram_type();
  mmu();
  gddr5();
  dma_objects();
  statuses();
  return nvfermitest::report("NvFermiFbTest");
}
