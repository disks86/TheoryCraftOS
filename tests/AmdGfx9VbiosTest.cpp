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

// Host test of the GFX9 video BIOS and the memory width (docs/Hardware/AMD/Vega.md 9.8, 16; AtomBios.md 5.2, 7.1.1, 7.1.2, 7.5, 9.2):
// the fetch order per chip, the VRAM copy through the aperture and through MM_INDEX, the ROM port of each SMUIO version, an un-posted
// GPU, no image anywhere, the facts (scratch base, BIOS_SCRATCH_4 module choice, memory type and width, boot clocks) on discrete chips
// and APUs, refusals (no or short firmware_info, a scratch base outside the BAR), every truncation and every bit flip of the image,
// the DF 3.6 channel decode and the width rule.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Vbios.hpp"
#include "FakeAmdGfx9Vram.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Vbios.hpp"

using namespace hardware::amd_gfx9;
using hardware::amd_atom::AtomError;
using hardware::amd_atom::AtomSource;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9RomPort;
using amdgfx9test::FakeAmdGfx9Vram;
using amdgfx9test::TestAllocator;
using amdgfx9test::VbiosModule;
using amdgfx9test::VbiosSpec;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMiB = 1ull << 20;
constexpr uint32_t kSmuio = 0x16800;   // 4.2: SMUIO segment 0 on every chip with a ROM port

struct Rig {
  explicit Rig(uint64_t aperture_bytes = 1 * kMiB, bool with_aperture = true)
      : vram(64 * kMiB, aperture_bytes), mmio(gpu.bar, time), access(mmio, with_aperture ? &vram.aperture : nullptr, 64 * kMiB) {
    vram.logging = false;
    vram.attach_index(gpu.bar);
  }
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  TestAllocator allocator;
  FakeAmdGfx9Vram vram;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdGfx9VramAccess access;
};

struct Fetched {
  explicit Fetched(TestAllocator& allocator) : vbios(allocator) {}
  Gfx9Vbios vbios;
  hardware::amd_atom::AtomFetchResult result;
};

void test_policy() {
  for (Chip c : {Chip::kRaven, Chip::kPicasso, Chip::kRaven2, Chip::kRenoir, Chip::kGreenSardine}) {
    CHECK(vbios_policy(c) == hardware::amd_atom::AtomFetchPolicy::AmdgpuApu);
  }
  for (Chip c : {Chip::kVega10, Chip::kVega12, Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) {
    CHECK(vbios_policy(c) == hardware::amd_atom::AtomFetchPolicy::AmdgpuDiscrete);
  }
}

void test_vram_copy() {
  // A posted Vega 10: the copy at VRAM offset 0 is taken, through the aperture, and nothing is written to a register.
  Rig rig;
  VbiosSpec spec;
  spec.modules = {VbiosModule{0x60, 16, 7, 3}, VbiosModule{0x61, 8, 7, 5}};
  const std::vector<uint8_t> image = amdgfx9test::build_vbios(spec);
  amdgfx9test::place_vbios(rig.vram, image);
  rig.gpu.bar.poke(4ull * (spec.scratch_base + 4), (1u << 16) | 0x5);   // BIOS_SCRATCH_4: module 1
  Fetched f(rig.allocator);
  f.result = fetch_vbios(rig.allocator, rig.gpu.bar, &rig.access, Chip::kVega10, true, f.vbios.bytes, &f.vbios.image);
  CHECK(f.result.ok());
  CHECK(f.result.source == AtomSource::VramBar);
  CHECK(f.vbios.image.is_open());
  CHECK(f.vbios.bytes.size() >= image.size());
  CHECK_EQ(rig.gpu.bar.write_count(), 0);
  VbiosFacts facts;
  CHECK(read_vbios_facts(f.vbios.image, rig.gpu.bar, Chip::kVega10, &facts) == AtomError::None);
  CHECK_EQ(facts.scratch_base, spec.scratch_base);
  CHECK_EQ(facts.firmware_capability, spec.capability);
  CHECK(facts.scratch_readable);
  CHECK_EQ(facts.bios_scratch4, (1u << 16) | 0x5);
  CHECK(facts.memory_present);
  CHECK_EQ(facts.memory.module_index, 1);
  CHECK_EQ(facts.memory.type, 0x61);
  CHECK_EQ(facts.memory.width_bits, 8u << 7);
  CHECK_EQ(facts.memory.vendor, 5);
  CHECK_EQ(facts.boot_sclk_10khz, spec.sclk_10khz);
  CHECK_EQ(facts.boot_mclk_10khz, spec.mclk_10khz);
  const VramWidth w = vram_width(Chip::kVega10, false, &facts, 0);
  CHECK_EQ(w.bits, 1024);
  CHECK(w.source == VramWidthSource::kVbios);
  // BIOS_SCRATCH_4 names module 0: the first.
  rig.gpu.bar.poke(4ull * (spec.scratch_base + 4), 0);
  CHECK(read_vbios_facts(f.vbios.image, rig.gpu.bar, Chip::kVega10, &facts) == AtomError::None);
  CHECK_EQ(facts.memory.width_bits, 2048);
  CHECK_EQ(facts.memory.type, 0x60);
}

void test_vram_copy_through_index() {
  // No aperture: the 256 KiB are read through MM_INDEX / MM_DATA (index writes, no other register).
  Rig rig(0, false);
  const std::vector<uint8_t> image = amdgfx9test::build_vbios(VbiosSpec{});
  amdgfx9test::place_vbios(rig.vram, image);
  Fetched f(rig.allocator);
  // The access exists (MM_INDEX), so the copy is a candidate.
  f.result = fetch_vbios(rig.allocator, rig.gpu.bar, &rig.access, Chip::kVega20, true, f.vbios.bytes, &f.vbios.image);
  CHECK(f.result.ok());
  CHECK(f.result.source == AtomSource::VramBar);
  CHECK_EQ(f.vbios.bytes.size(), hardware::amd_atom::kVramImageBytes);
  for (const auto& w : rig.gpu.bar.writes()) {
    CHECK(w.offset == 4ull * hardware::amd_core::fixed_reg::kMmIndex || w.offset == 4ull * hardware::amd_core::fixed_reg::kMmIndexHi);
  }
}

void test_rom_port() {
  struct Case { Chip chip; uint32_t index, data; };
  for (Case c : {Case{Chip::kVega10, 0x28, 0x29}, Case{Chip::kVega12, 0x28, 0x29}, Case{Chip::kVega20, 0xE4, 0xE5},
                 Case{Chip::kArcturus, 0xE4, 0xE5}, Case{Chip::kAldebaran, 0xE5, 0xE6}}) {
    Rig rig;
    VbiosSpec spec;
    spec.sclk_10khz = 100000 + static_cast<uint32_t>(c.chip);
    const std::vector<uint8_t> image = amdgfx9test::build_vbios(spec);
    FakeAmdGfx9RomPort port(rig.gpu.bar, kSmuio + c.index, kSmuio + c.data, image);
    // Not posted: the VRAM copy is no candidate (AtomBios.md 7.1.1) even though VRAM holds one.
    amdgfx9test::place_vbios(rig.vram, image);
    Fetched f(rig.allocator);
    AmdGfx9VbiosSources sources(rig.allocator, rig.gpu.bar, &rig.access, c.chip);
    f.result = fetch_vbios(rig.allocator, rig.gpu.bar, &rig.access, c.chip, false, f.vbios.bytes, &f.vbios.image);
    CHECK(f.result.ok());
    CHECK(f.result.source == AtomSource::RomPort);
    CHECK_EQ(port.index_writes(), 2);   // the header, then the image, each from flash address 0 (NBIO 6.1 / 7.4: no ROM offset)
    CHECK(port.data_reads() > 0);
    VbiosFacts facts;
    CHECK(read_vbios_facts(f.vbios.image, rig.gpu.bar, c.chip, &facts) == AtomError::None);
    CHECK_EQ(facts.boot_sclk_10khz, spec.sclk_10khz);
    // The sources answer only the two they can read.
    ByteBuffer out(rig.allocator);
    for (AtomSource s : {AtomSource::Atrm, AtomSource::Vfct, AtomSource::Spm, AtomSource::RomBar, AtomSource::PlatformRom,
                         AtomSource::DisabledRom}) {
      CHECK(!sources.read(s, out));
      CHECK_EQ(sources.reads(s), 1);
    }
    CHECK(sources.read(AtomSource::RomPort, out));
    CHECK(sources.read(AtomSource::VramBar, out));
  }
}

void test_no_image() {
  // VRAM holds garbage, the flash is erased: no image, and the error says so.
  Rig rig;
  rig.vram.fill = 0xFF;
  FakeAmdGfx9RomPort port(rig.gpu.bar, kSmuio + 0x28, kSmuio + 0x29, {});
  Fetched f(rig.allocator);
  f.result = fetch_vbios(rig.allocator, rig.gpu.bar, &rig.access, Chip::kVega10, true, f.vbios.bytes, &f.vbios.image);
  CHECK(!f.result.ok());
  CHECK(!f.vbios.image.is_open());
  CHECK_EQ(port.index_writes(), 1);   // only the header was read
  // Without any VRAM access the VRAM copy reads as absent.
  AmdGfx9VbiosSources none(rig.allocator, rig.gpu.bar, nullptr, Chip::kVega10);
  ByteBuffer out(rig.allocator);
  CHECK(!none.read(AtomSource::VramBar, out));
  // An APU has no ROM port (7.1.2), whatever the registers hold.
  AmdGfx9VbiosSources apu(rig.allocator, rig.gpu.bar, &rig.access, Chip::kRaven);
  CHECK(!apu.read(AtomSource::RomPort, out));
  // A VRAM smaller than one dword holds no copy.
  FakeAmdGfx9Vram tiny(2, 2);
  AmdGfx9VramAccess tiny_access(rig.mmio, &tiny.aperture, 2);
  AmdGfx9VbiosSources small(rig.allocator, rig.gpu.bar, &tiny_access, Chip::kVega10);
  CHECK(!small.read(AtomSource::VramBar, out));
}

void test_apu() {
  for (Chip chip : {Chip::kRaven, Chip::kRaven2, Chip::kRenoir}) {
    Rig rig;
    VbiosSpec spec;
    spec.apu = true;
    spec.apu_channels = 2;
    const std::vector<uint8_t> image = amdgfx9test::build_vbios(spec);
    amdgfx9test::place_vbios(rig.vram, image);
    Fetched f(rig.allocator);
    f.result = fetch_vbios(rig.allocator, rig.gpu.bar, &rig.access, chip, true, f.vbios.bytes, &f.vbios.image);
    CHECK(f.result.ok() && f.result.source == AtomSource::VramBar);
    VbiosFacts facts;
    CHECK(read_vbios_facts(f.vbios.image, rig.gpu.bar, chip, &facts) == AtomError::None);
    CHECK(facts.memory_present);
    CHECK_EQ(facts.memory.width_bits, 128);   // two 64-bit UMA channels
    CHECK_EQ(facts.memory.type, 0x18);
    CHECK(vram_width(chip, false, &facts, 0).source == VramWidthSource::kVbios);
    // The APU reads the integrated-system table, not VRAM_Info: a discrete-style image gives no memory there.
    VbiosSpec discrete;
    const std::vector<uint8_t> other = amdgfx9test::build_vbios(discrete);
    amdgfx9test::place_vbios(rig.vram, other);
    Fetched g(rig.allocator);
    g.result = fetch_vbios(rig.allocator, rig.gpu.bar, &rig.access, chip, true, g.vbios.bytes, &g.vbios.image);
    CHECK(g.result.ok());
    CHECK(read_vbios_facts(g.vbios.image, rig.gpu.bar, chip, &facts) == AtomError::None);
    CHECK(!facts.memory_present);
    CHECK(facts.memory_error == AtomError::TableMissing);
    CHECK(vram_width(chip, false, &facts, 0).source == VramWidthSource::kNone);
  }
}

void test_refusals() {
  TestAllocator allocator;
  FakeAmdGfx9Gpu gpu;
  auto facts_of = [&](const VbiosSpec& spec, VbiosFacts* facts) {
    const std::vector<uint8_t> image = amdgfx9test::build_vbios(spec);
    hardware::amd_atom::AmdAtomImage parsed;
    if (parsed.open(ConstByteView(image.data(), image.size())) != AtomError::None) return AtomError::NotOpen;
    return read_vbios_facts(parsed, gpu.bar, Chip::kVega20, facts);
  };
  VbiosFacts facts;
  VbiosSpec spec;
  spec.firmware_info = false;
  CHECK(facts_of(spec, &facts) == AtomError::TableMissing);
  spec = VbiosSpec();
  spec.short_firmware_info = true;
  CHECK(facts_of(spec, &facts) == AtomError::BadRevision);
  // A scratch base the BAR cannot hold: nothing is read from it, module 0 is used.
  gpu.bar.poke(4ull * (0x05C9 + 4), 1u << 16);
  for (uint32_t base : {0xFFFFFFF0u, static_cast<uint32_t>(amdgfx9test::kBarBytes / 4 - 7), static_cast<uint32_t>(amdgfx9test::kBarBytes / 4)}) {
    spec = VbiosSpec();
    spec.scratch_base = base;
    spec.modules = {VbiosModule{0x60, 16, 7, 1}, VbiosModule{0x60, 4, 7, 1}};
    CHECK(facts_of(spec, &facts) == AtomError::None);
    CHECK(!facts.scratch_readable);
    CHECK_EQ(facts.bios_scratch4, 0);
    CHECK_EQ(facts.memory.width_bits, 2048);
  }
  // The last eight dwords of the BAR still hold the scratch registers.
  spec = VbiosSpec();
  spec.scratch_base = static_cast<uint32_t>(amdgfx9test::kBarBytes / 4 - 8);
  CHECK(facts_of(spec, &facts) == AtomError::None && facts.scratch_readable);
  // No boot clocks: they stay 0 and the facts are still read.
  spec = VbiosSpec();
  spec.sclk_10khz = 0;
  CHECK(facts_of(spec, &facts) == AtomError::None);
  CHECK_EQ(facts.boot_sclk_10khz, 0);
  CHECK_EQ(facts.boot_mclk_10khz, 0);
  // No memory table: reported, not refused.
  spec = VbiosSpec();
  spec.memory_table = false;
  CHECK(facts_of(spec, &facts) == AtomError::None);
  CHECK(!facts.memory_present);
  (void)allocator;
}

void test_truncation_and_bit_flips() {
  FakeAmdGfx9Gpu gpu;
  VbiosSpec spec;
  spec.modules = {VbiosModule{0x60, 16, 7, 1}, VbiosModule{0x50, 8, 5, 2}};
  const std::vector<uint8_t> image = amdgfx9test::build_vbios(spec);
  gpu.bar.poke(4ull * (spec.scratch_base + 4), 1u << 16);
  // Every truncation: open or refuse, never read outside the bytes (ASan).
  uint32_t opened = 0;
  for (size_t n = 0; n <= image.size(); ++n) {
    std::vector<uint8_t> cut(image.begin(), image.begin() + static_cast<long>(n));
    hardware::amd_atom::AmdAtomImage parsed;
    if (parsed.open(ConstByteView(cut.data(), cut.size())) != AtomError::None) continue;
    ++opened;
    VbiosFacts facts;
    const AtomError e = read_vbios_facts(parsed, gpu.bar, Chip::kVega10, &facts);
    if (e == AtomError::None && facts.memory_present) CHECK(facts.memory.width_bits == (8u << 5) || facts.memory.width_bits == 2048);
  }
  CHECK(opened > 0);
  // Every bit of the first 0x800 bytes (headers, master tables, firmware_info, vram_info): no crash, and a success is consistent.
  const size_t span = image.size() < 0x800 ? image.size() : 0x800;
  uint32_t ok = 0;
  for (size_t at = 0; at < span; ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = image;
      flipped[at] = static_cast<uint8_t>(flipped[at] ^ (1u << bit));
      hardware::amd_atom::AmdAtomImage parsed;
      if (parsed.open(ConstByteView(flipped.data(), flipped.size())) != AtomError::None) continue;
      VbiosFacts facts;
      if (read_vbios_facts(parsed, gpu.bar, Chip::kVega10, &facts) != AtomError::None) continue;
      ++ok;
      if (facts.memory_present) CHECK(facts.memory.width_bits <= (uint32_t{255} << 15));
      if (facts.scratch_readable) CHECK(uint64_t{facts.scratch_base} + 8 <= amdgfx9test::kBarBytes / 4);
    }
  }
  CHECK(ok > 0);
}

void test_df_channels() {
  // 9.8 / G-DFCHAN: IntLvNumChan [5:2] of DF_CS_UMC_AON0_DramBaseAddress0, DF 3.6 only.
  const uint32_t want[16] = {1, 2, 0, 4, 0, 8, 0, 16, 32, 0, 0, 0, 2, 4, 8, 0};
  for (uint32_t e = 0; e < 16; ++e) {
    const uint32_t reg = (e << 2) | 0x1 | 0xFFFFF000u;   // the other fields must not matter
    for (Chip c : {Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) CHECK_EQ(df_hbm_channels(c, reg), want[e]);
    for (Chip c : {Chip::kVega10, Chip::kVega12, Chip::kRaven, Chip::kRaven2, Chip::kRenoir}) CHECK_EQ(df_hbm_channels(c, reg), 0);
  }
  CHECK(df_channel_register_known(Chip::kVega20));
  CHECK(!df_channel_register_known(Chip::kVega10));
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
  const uint64_t at = 4ull * (0x7000 + 0x44);
  gpu.bar.poke(at, 7u << 2);
  CHECK_EQ(read_df_hbm_channels(mmio, Chip::kVega20), 16);
  CHECK_EQ(read_df_hbm_channels(mmio, Chip::kVega10), 0);
  CHECK_EQ(gpu.bar.read_count(at), 1);   // Vega 10's DF register is not in a companion: never read
  gpu.bar.poke(at, 0xFFFFFFFFu);
  CHECK_EQ(read_df_hbm_channels(mmio, Chip::kArcturus), 0);   // a lost device
}

void test_width_rule() {
  VbiosFacts vbios;
  vbios.memory_present = true;
  vbios.memory.width_bits = 4096;
  // 16: a Vega 10 VF assumes 2048 bits whatever else is known; another chip's VF follows the usual rule.
  VramWidth w = vram_width(Chip::kVega10, true, &vbios, 4);
  CHECK(w.bits == 2048 && w.source == VramWidthSource::kVfDefault);
  w = vram_width(Chip::kVega20, true, nullptr, 4);
  CHECK(w.bits == 512 && w.source == VramWidthSource::kDataFabric);
  // The VBIOS wins over the data fabric.
  w = vram_width(Chip::kVega20, false, &vbios, 4);
  CHECK(w.bits == 4096 && w.source == VramWidthSource::kVbios);
  // A VBIOS without a width falls back to the channel count: 128 bits each on a discrete GPU, 64 on an APU.
  vbios.memory.width_bits = 0;
  w = vram_width(Chip::kArcturus, false, &vbios, 32);
  CHECK(w.bits == 4096 && w.source == VramWidthSource::kDataFabric);
  vbios.memory_present = false;
  vbios.memory.width_bits = 1024;   // ignored: the table was not read
  w = vram_width(Chip::kRaven, false, &vbios, 2);
  CHECK(w.bits == 128 && w.source == VramWidthSource::kDataFabric);
  w = vram_width(Chip::kVega10, false, nullptr, 0);
  CHECK(w.bits == 0 && w.source == VramWidthSource::kNone);
  CHECK(strcmp(vram_width_source_name(VramWidthSource::kVbios), "VBIOS") == 0);
  CHECK(strcmp(vram_width_source_name(VramWidthSource::kNone), "unknown") == 0);
  CHECK(strcmp(vram_width_source_name(VramWidthSource::kDataFabric), "data fabric") == 0);
  CHECK(strcmp(vram_width_source_name(VramWidthSource::kVfDefault), "VF default") == 0);
}

void test_allocation_failure() {
  // Out of memory while copying: the source answers absent, nothing is left half-read.
  Rig rig;
  amdgfx9test::place_vbios(rig.vram, amdgfx9test::build_vbios(VbiosSpec{}));
  AmdGfx9VbiosSources sources(rig.allocator, rig.gpu.bar, &rig.access, Chip::kVega10);
  ByteBuffer out(rig.allocator);
  rig.allocator.count = 0;
  rig.allocator.fail_at = 0;
  CHECK(!sources.read(AtomSource::VramBar, out));
  CHECK_EQ(out.size(), 0);
  rig.allocator.fail_at = -1;
  CHECK(sources.read(AtomSource::VramBar, out));
}

}  // namespace

int main() {
  test_policy();
  test_vram_copy();
  test_vram_copy_through_index();
  test_rom_port();
  test_no_image();
  test_apu();
  test_refusals();
  test_truncation_and_bit_flips();
  test_df_channels();
  test_width_rule();
  test_allocation_failure();
  if (g_failed) {
    printf("AmdGfx9VbiosTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9VbiosTest: all passed\n");
  return 0;
}
