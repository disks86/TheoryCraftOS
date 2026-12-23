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

// Host test of AmdAtomFetch (docs/Hardware/AMD/AtomBios.md 5.2, 7.1): the source order of each driver and its acceptance rule, the VFCT walk
// (matching, every truncated prefix, every single-bit flip), the ATRM loop, the VRAM copy, the ROM port of SI/CIK/VI/SOC15 against a model of
// the flash (with the SMUIO and NBIO version tables), and every disabled-ROM sequence as an exact write order, restore included, with the ROM
// decoding only while the document's registers say so; the RV730 SPLL wait running out.
#include <stdio.h>
#include <map>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdAtomFetch.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }
std::vector<uint8_t> vec(ConstByteView v) { return std::vector<uint8_t>(v.begin(), v.end()); }

// A valid image whose length is exactly byte 2 x 512.
std::vector<uint8_t> make_image(uint8_t fill = 0x11) {
  ImageBuilder b;
  (void)b.data(4, std::vector<uint8_t>(0x40, fill));
  (void)b.raw(std::vector<uint8_t>(0x300, fill));
  std::vector<uint8_t> image = b.build();
  image.resize(image[2] * 512u, fill);
  return image;
}

bool same_order(const AtomFetchOrder& order, std::vector<AtomSource> wanted) {
  if (order.count != wanted.size()) return false;
  for (size_t i = 0; i < wanted.size(); ++i)
    if (order.sources[i] != wanted[i]) return false;
  return true;
}

void test_order() {
  using S = AtomSource;
  AtomFetchFacts f;
  CHECK(same_order(fetch_order(AtomFetchPolicy::AmdgpuApu, f), {S::Vfct, S::VramBar, S::RomBar, S::PlatformRom}));

  // amdgpu discrete: fixed + not posted: no VRAM BAR; platform ROM before the ROM BAR when not shadowed/boot VGA.
  CHECK(same_order(fetch_order(AtomFetchPolicy::AmdgpuDiscrete, f),
                   {S::Atrm, S::Vfct, S::Spm, S::PlatformRom, S::RomBar, S::RomPort, S::DisabledRom}));
  f.posted = true;
  CHECK(same_order(fetch_order(AtomFetchPolicy::AmdgpuDiscrete, f),
                   {S::Atrm, S::Vfct, S::Spm, S::VramBar, S::PlatformRom, S::RomBar, S::RomPort, S::DisabledRom}));
  f.bar0_present = false;
  CHECK(same_order(fetch_order(AtomFetchPolicy::AmdgpuDiscrete, f),
                   {S::Atrm, S::Vfct, S::Spm, S::PlatformRom, S::RomBar, S::RomPort, S::DisabledRom}));
  f.bar0_present = true;
  f.removable = true;
  f.rom_shadow_or_boot_vga = true;
  CHECK(same_order(fetch_order(AtomFetchPolicy::AmdgpuDiscrete, f), {S::Vfct, S::Spm, S::VramBar, S::RomBar, S::PlatformRom, S::RomPort, S::DisabledRom}));

  AtomFetchFacts r;
  CHECK(same_order(fetch_order(AtomFetchPolicy::Radeon, r), {S::Atrm, S::Vfct, S::RomBar, S::DisabledRom, S::PlatformRom}));
  r.posted = true;
  CHECK(same_order(fetch_order(AtomFetchPolicy::Radeon, r), {S::Atrm, S::Vfct, S::VramBar, S::RomBar, S::DisabledRom, S::PlatformRom}));
  r.posted = false;
  r.igp = true;
  CHECK(same_order(fetch_order(AtomFetchPolicy::Radeon, r), {S::Vfct, S::VramBar, S::RomBar, S::DisabledRom, S::PlatformRom}));
}

void test_fetch_image() {
  drivertest::DmaArena arena{4u << 20};
  const std::vector<uint8_t> good = make_image();
  std::vector<uint8_t> no_atom = good;
  no_atom[ImageBuilder::kRomHeader + 4] = 'X';
  std::vector<uint8_t> garbage(1024, 0);

  // amdgpu: invalid candidates are discarded and the next source is tried.
  {
    FakeImageSources sources;
    sources.images[AtomSource::Vfct] = garbage;
    sources.images[AtomSource::RomBar] = no_atom;
    sources.images[AtomSource::PlatformRom] = good;
    ByteBuffer out(arena);
    AtomFetchFacts f;
    f.rom_shadow_or_boot_vga = true;
    const AtomFetchResult r = fetch_image(AtomFetchPolicy::AmdgpuDiscrete, fetch_order(AtomFetchPolicy::AmdgpuDiscrete, f), sources, out);
    CHECK(r.ok());
    CHECK(r.source == AtomSource::PlatformRom);
    CHECK(r.rejected == 2);
    CHECK(r.tried == 5);   // ATRM, VFCT, SPM, ROM BAR, platform ROM
    CHECK(vec(out.view()) == good);
  }
  // amdgpu: nothing valid.
  {
    FakeImageSources sources;
    sources.images[AtomSource::Vfct] = garbage;
    ByteBuffer out(arena);
    const AtomFetchResult r = fetch_image(AtomFetchPolicy::AmdgpuApu, fetch_order(AtomFetchPolicy::AmdgpuApu, {}), sources, out);
    CHECK(r.error == AtomError::NoImage);
    CHECK(out.size() == 0);
    CHECK(sources.reads.size() == 4);
  }
  // radeon: a source without 55 AA is skipped; the first one with it is chosen; a 7.2 failure then ends the search.
  {
    FakeImageSources sources;
    sources.images[AtomSource::Vfct] = garbage;
    sources.images[AtomSource::RomBar] = no_atom;
    sources.images[AtomSource::DisabledRom] = good;
    ByteBuffer out(arena);
    const AtomFetchResult r = fetch_image(AtomFetchPolicy::Radeon, fetch_order(AtomFetchPolicy::Radeon, {}), sources, out);
    CHECK(r.error == AtomError::NoAtomSignature);
    CHECK(r.source == AtomSource::RomBar);
    CHECK(r.rejected == 1);
    CHECK(out.size() == 0);
    CHECK(sources.reads.back() == AtomSource::RomBar);   // the disabled ROM was never tried
  }
  {
    FakeImageSources sources;
    sources.images[AtomSource::Atrm] = std::vector<uint8_t>();   // read succeeds with nothing: not accepted
    sources.images[AtomSource::RomBar] = good;
    ByteBuffer out(arena);
    const AtomFetchResult r = fetch_image(AtomFetchPolicy::Radeon, fetch_order(AtomFetchPolicy::Radeon, {}), sources, out);
    CHECK(r.ok());
    CHECK(r.source == AtomSource::RomBar);
    CHECK(vec(out.view()) == good);
  }
}

void test_vfct() {
  const std::vector<uint8_t> a = make_image(0x22), b = make_image(0x33);
  VfctBuilder builder;
  builder.entries.push_back({1, 0, 0, 0x1002, 0x73BF, 0x1002, 0x0E3A, 0xC1, a});
  builder.entries.push_back({3, 0, 0, 0x1002, 0x1638, 0x17AA, 0x3F1A, 0x00, b});
  const std::vector<uint8_t> table = builder.build();

  AtomVfctImage found;
  CHECK(find_vfct_image(view(table), {3, 0, 0, 0x1002, 0x1638}, &found) == AtomError::None);
  CHECK(vec(found.image) == b);
  CHECK(found.subsystem_vendor == 0x17AA && found.subsystem_id == 0x3F1A && found.revision == 0);
  CHECK(find_vfct_image(view(table), {1, 0, 0, 0x1002, 0x73BF}, &found) == AtomError::None);
  CHECK(vec(found.image) == a);
  CHECK(found.revision == 0xC1);

  // Each identity field must match.
  CHECK(find_vfct_image(view(table), {2, 0, 0, 0x1002, 0x1638}, &found) == AtomError::NoImage);
  CHECK(find_vfct_image(view(table), {3, 1, 0, 0x1002, 0x1638}, &found) == AtomError::NoImage);
  CHECK(find_vfct_image(view(table), {3, 0, 1, 0x1002, 0x1638}, &found) == AtomError::NoImage);
  CHECK(find_vfct_image(view(table), {3, 0, 0, 0x1022, 0x1638}, &found) == AtomError::NoImage);
  CHECK(find_vfct_image(view(table), {3, 0, 0, 0x1002, 0x1639}, &found) == AtomError::NoImage);

  // The ACPI length bounds the walk even when more bytes are given.
  std::vector<uint8_t> shorter = table;
  put32(shorter, 4, static_cast<uint32_t>(table.size() - 1));
  CHECK(find_vfct_image(view(shorter), {3, 0, 0, 0x1002, 0x1638}, &found) == AtomError::TableMalformed);
  CHECK(find_vfct_image(view(shorter), {1, 0, 0, 0x1002, 0x73BF}, &found) == AtomError::None);
  // An image length that runs past the table.
  std::vector<uint8_t> long_image = table;
  put32(long_image, 0x4C + 0x18, 0xFFFFFFF0u);
  CHECK(find_vfct_image(view(long_image), {1, 0, 0, 0x1002, 0x73BF}, &found) == AtomError::TableMalformed);
  // VBIOSImageOffset beyond the table: no image.
  std::vector<uint8_t> far = table;
  put32(far, 0x34, 0x7FFFFFFF);
  CHECK(find_vfct_image(view(far), {1, 0, 0, 0x1002, 0x73BF}, &found) == AtomError::NoImage);

  // Every truncated prefix: the second image is found only when all of it is there; nothing reads outside the prefix.
  const uint64_t second_end = table.size();
  const uint64_t first_end = 0x4C + 28 + a.size();
  for (uint64_t n = 0; n <= table.size(); ++n) {
    std::vector<uint8_t> prefix(table.begin(), table.begin() + n);
    const AtomError e2 = find_vfct_image(view(prefix), {3, 0, 0, 0x1002, 0x1638}, &found);
    CHECK((e2 == AtomError::None) == (n == second_end));
    const AtomError e1 = find_vfct_image(view(prefix), {1, 0, 0, 0x1002, 0x73BF}, &found);
    CHECK((e1 == AtomError::None) == (n >= first_end));
    if (e1 == AtomError::None) CHECK(found.image.data() >= prefix.data() && found.image.end() <= prefix.data() + prefix.size());
  }
  // Every single-bit flip: never outside the table; a match is a real match.
  for (uint64_t bit = 0; bit < table.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = table;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const AtomPciIdentity id{3, 0, 0, 0x1002, 0x1638};
    if (find_vfct_image(view(flipped), id, &found) == AtomError::None) {
      CHECK(found.image.data() >= flipped.data() && found.image.end() <= flipped.data() + flipped.size());
      CHECK(found.bus == 3 && found.device == 0 && found.function == 0 && found.vendor_id == 0x1002 && found.device_id == 0x1638);
    }
  }
}

void test_atrm_and_vram() {
  drivertest::DmaArena arena{4u << 20};
  std::vector<uint8_t> image(10000);
  for (size_t i = 0; i < image.size(); ++i) image[i] = static_cast<uint8_t>(i * 7);
  {
    FakeAtrm atrm;
    atrm.image = image;
    ByteBuffer out(arena);
    const AtomAtrmRead r = read_atrm(atrm, out);
    CHECK(r.ok());
    CHECK(r.full_pieces == 2);
    CHECK(vec(out.view()) == image);
    CHECK(atrm.calls.size() == 3);
    CHECK(atrm.calls[0] == std::make_pair(0u, 4096u) && atrm.calls[1] == std::make_pair(4096u, 4096u) && atrm.calls[2] == std::make_pair(8192u, 4096u));
  }
  {
    // A multiple of 4 KB: the call past the end fails and ends the read.
    FakeAtrm atrm;
    atrm.image.assign(8192, 0x55);
    ByteBuffer out(arena);
    const AtomAtrmRead r = read_atrm(atrm, out);
    CHECK(r.ok() && r.full_pieces == 2 && out.size() == 8192 && atrm.calls.size() == 3);
  }
  {
    // More than 256 KB: exactly 64 pieces.
    FakeAtrm atrm;
    atrm.image.assign(300 * 1024, 0x55);
    ByteBuffer out(arena);
    const AtomAtrmRead r = read_atrm(atrm, out);
    CHECK(r.ok() && r.full_pieces == 64 && out.size() == kAtrmMaxBytes && atrm.calls.size() == 64);
  }
  {
    FakeAtrm atrm;
    atrm.image = image;
    atrm.fail_at_call = 0;
    ByteBuffer out(arena);
    CHECK(read_atrm(atrm, out).error == AtomError::NoImage);
    CHECK(out.size() == 0);
  }
  {
    // A method returning more than asked: each piece is cut to 4 KB, the read goes on; the third (1808 + 16 bytes) is short and ends it.
    FakeAtrm atrm;
    atrm.image = image;
    atrm.extra = 16;
    ByteBuffer out(arena);
    const AtomAtrmRead r = read_atrm(atrm, out);
    CHECK(r.ok() && r.full_pieces == 2);
    CHECK(out.size() == 8192 + 1808 + 16);
    CHECK(std::vector<uint8_t>(out.view().begin(), out.view().begin() + 8192) == std::vector<uint8_t>(image.begin(), image.begin() + 8192));
  }
  {
    FakeAtrm atrm;
    atrm.image = image;
    atrm.fail_at_call = 1;
    ByteBuffer out(arena);
    const AtomAtrmRead r = read_atrm(atrm, out);
    CHECK(r.ok() && r.full_pieces == 1 && out.size() == 4096);
  }

  std::vector<uint8_t> bar(300 * 1024);
  for (size_t i = 0; i < bar.size(); ++i) bar[i] = static_cast<uint8_t>(i >> 3);
  ByteBuffer out(arena);
  CHECK(copy_vram_image(view(bar), out) == AtomError::None);
  CHECK(out.size() == kVramImageBytes);
  CHECK(std::vector<uint8_t>(out.view().begin(), out.view().end()) == std::vector<uint8_t>(bar.begin(), bar.begin() + kVramImageBytes));
  CHECK(copy_vram_image(view(bar).first(1000), out) == AtomError::None && out.size() == 1000);
  CHECK(copy_vram_image(ConstByteView(), out) == AtomError::NoImage && out.size() == 0);
  drivertest::DmaArena tiny{1u << 20};
  tiny.fail_after(0);
  ByteBuffer small(tiny);
  CHECK(copy_vram_image(view(bar), small) == AtomError::OutOfMemory);
}

void test_rom_port_si_cik_vi() {
  drivertest::DmaArena arena{4u << 20};
  const std::vector<uint8_t> image = make_image();
  std::vector<uint8_t> flash = image;
  flash.resize(image.size() + 4096, 0xFF);

  {
    RegisterModel mmio("mmio", 0x10000);
    FakeDirectRomPort port(mmio, 0x2A * 4, 0x2B * 4, flash);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::None);
    CHECK(vec(out.view()) == image);
    CHECK(mmio.wrote_exactly({{0xA8, 0}, {0xA8, 0}}));
    CHECK(port.data_reads == kRomPortHeaderBytes / 4 + image.size() / 4);
    CHECK(mmio.violations().empty());
  }
  for (bool vi : {false, true}) {
    RegisterModel mmio("mmio", 0x10000);
    const uint32_t index = vi ? 0x1AC * 4 : 0x80 * 4, data = vi ? 0x1AD * 4 : 0x81 * 4;
    FakeSmcRomPort port(mmio, index, data, flash);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {vi ? AtomRomPortKind::Vi : AtomRomPortKind::Cik, 0, 0, 0}, out) == AtomError::None);
    CHECK(vec(out.view()) == image);
    // ixROM_INDEX to the index register, 0 to the data register, ixROM_DATA to the index register; twice (header, then image).
    const std::vector<RegisterModel::Write> once = {{index, 0xC0600010}, {data, 0}, {index, 0xC0600014}};
    std::vector<RegisterModel::Write> twice = once;
    twice.insert(twice.end(), once.begin(), once.end());
    CHECK(mmio.wrote_exactly(twice));
    CHECK(port.data_reads == kRomPortHeaderBytes / 4 + image.size() / 4);
  }
  // Header failures.
  {
    std::vector<uint8_t> bad = flash;
    bad[1] = 0xAB;
    RegisterModel mmio("mmio", 0x10000);
    FakeDirectRomPort port(mmio, 0x2A * 4, 0x2B * 4, bad);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::NoRomSignature);
    CHECK(port.data_reads == kRomPortHeaderBytes / 4);
  }
  {
    std::vector<uint8_t> bad = flash;
    bad[0x39] = '1';
    RegisterModel mmio("mmio", 0x10000);
    FakeDirectRomPort port(mmio, 0x2A * 4, 0x2B * 4, bad);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::NoAtiSignature);
  }
  {
    std::vector<uint8_t> bad = flash;
    bad[2] = 0;
    RegisterModel mmio("mmio", 0x10000);
    FakeDirectRomPort port(mmio, 0x2A * 4, 0x2B * 4, bad);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::TooShort);
  }
  {
    // The image fails 7.2 after the read.
    std::vector<uint8_t> bad = flash;
    bad[ImageBuilder::kRomHeader + 5] = 'X';
    RegisterModel mmio("mmio", 0x10000);
    FakeDirectRomPort port(mmio, 0x2A * 4, 0x2B * 4, bad);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::NoAtomSignature);
    CHECK(out.size() == 0);
  }
  {
    // A flash with nothing on it (all-ones): no signature.
    RegisterModel mmio("mmio", 0x10000);
    FakeDirectRomPort port(mmio, 0x2A * 4, 0x2B * 4, {});
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::NoRomSignature);
  }
  {
    // Registers beyond the BAR: refused before any access.
    RegisterModel mmio("mmio", 0xA8);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::BadArgument);
    CHECK(mmio.accesses().empty());
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Soc15, 0x10, 0xFFFFFFFF, 0}, out) == AtomError::BadArgument);
  }
  {
    drivertest::DmaArena tiny{1u << 20};
    tiny.fail_after(0);
    RegisterModel mmio("mmio", 0x10000);
    FakeDirectRomPort port(mmio, 0x2A * 4, 0x2B * 4, flash);
    ByteBuffer out(tiny);
    CHECK(read_rom_port(mmio, {AtomRomPortKind::Si, 0, 0, 0}, out) == AtomError::OutOfMemory);
  }
}

void test_rom_port_soc15() {
  drivertest::DmaArena arena{8u << 20};
  // The SMUIO table of 5.2.
  struct Row { AtomIpVersion v; uint32_t index, data; };
  const Row rows[] = {
      {{9, 0, 0}, 0x28, 0x29},   {{9, 0, 1}, 0x28, 0x29},   {{10, 0, 0}, 0x28, 0x29},  {{10, 0, 1}, 0x28, 0x29}, {{10, 0, 2}, 0x28, 0x29},
      {{11, 0, 0}, 0xE4, 0xE5},  {{11, 0, 2}, 0xE4, 0xE5},  {{11, 0, 3}, 0xE4, 0xE5},  {{11, 0, 4}, 0xE4, 0xE5}, {{11, 0, 7}, 0xE4, 0xE5},
      {{11, 0, 8}, 0xE4, 0xE5},  {{11, 0, 6}, 0xE5, 0xE6},  {{11, 0, 10}, 0xE5, 0xE6}, {{11, 0, 11}, 0xE5, 0xE6}, {{11, 5, 0}, 0xE5, 0xE6},
      {{11, 5, 2}, 0xE5, 0xE6},  {{13, 0, 1}, 0xE5, 0xE6},  {{13, 0, 2}, 0xE5, 0xE6},  {{13, 0, 9}, 0xE5, 0xE6}, {{13, 0, 10}, 0xE5, 0xE6},
      {{13, 0, 6}, 0xE4, 0xE5},  {{13, 0, 8}, 0xE4, 0xE5},  {{14, 0, 0}, 0xE4, 0xE5},  {{14, 0, 1}, 0xE4, 0xE5}, {{14, 0, 2}, 0xE4, 0xE5},
      {{15, 0, 8}, 0xE4, 0xE5},
  };
  for (const Row& row : rows) {
    uint32_t index = 0, data = 0;
    CHECK(smuio_rom_port_offsets(row.v, &index, &data));
    CHECK(index == row.index && data == row.data);
  }
  for (AtomIpVersion none : {AtomIpVersion{13, 0, 3}, AtomIpVersion{13, 0, 11}, AtomIpVersion{15, 0, 0}, AtomIpVersion{15, 0, 3},
                             AtomIpVersion{15, 0, 5}, AtomIpVersion{12, 0, 0}}) {
    uint32_t index = 0, data = 0;
    CHECK(!smuio_rom_port_offsets(none, &index, &data));
  }
  for (AtomIpVersion v : {AtomIpVersion{4, 3, 0}, AtomIpVersion{4, 3, 1}, AtomIpVersion{6, 3, 1}, AtomIpVersion{7, 11, 4}, AtomIpVersion{6, 3, 2},
                          AtomIpVersion{7, 10, 0}})
    CHECK(nbio_has_rom_offset(v));
  for (AtomIpVersion v : {AtomIpVersion{7, 9, 0}, AtomIpVersion{2, 3, 0}, AtomIpVersion{7, 11, 0}}) CHECK(!nbio_has_rom_offset(v));
  CHECK(rom_start_from_offset_ctrl({4, 3, 0}, 0xFFFFFF82) == (2u << 17));   // bits 6:0 only
  CHECK(rom_start_from_offset_ctrl({6, 3, 2}, 1) == (2u << 17));            // 6.3.2 adds 1
  CHECK(rom_start_from_offset_ctrl({7, 9, 0}, 5) == 0);                     // not read on other versions

  const uint32_t smuio_base = 0x16A00, nbio_base = 0x0;
  const std::vector<uint8_t> image = make_image();
  const uint32_t start = 3u << 17;
  std::vector<uint8_t> flash(start, 0x00);
  flash.insert(flash.end(), image.begin(), image.end());
  {
    RegisterModel mmio("mmio", 0x80000);
    mmio.poke(uint64_t{nbio_base + kRomOffsetCtrl} * 4, 3);
    FakeDirectRomPort port(mmio, uint64_t{smuio_base + 0xE4} * 4, uint64_t{smuio_base + 0xE5} * 4, flash);
    AtomRomPort p;
    CHECK(rom_port_soc15(mmio, false, {11, 0, 0}, smuio_base, {4, 3, 0}, nbio_base, &p) == AtomError::None);
    CHECK(p.kind == AtomRomPortKind::Soc15 && p.index_register == smuio_base + 0xE4 && p.data_register == smuio_base + 0xE5 && p.start_address == start);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, p, out) == AtomError::None);
    CHECK(vec(out.view()) == image);
    CHECK(mmio.wrote_exactly({{uint64_t{smuio_base + 0xE4} * 4, start}, {uint64_t{smuio_base + 0xE4} * 4, start}}));
  }
  {
    // NBIO 7.9: REGS_ROM_OFFSET_CTRL is not read, the start is 0.
    RegisterModel mmio("mmio", 0x80000);
    FakeDirectRomPort port(mmio, uint64_t{smuio_base + 0x28} * 4, uint64_t{smuio_base + 0x29} * 4, image);
    AtomRomPort p;
    CHECK(rom_port_soc15(mmio, false, {9, 0, 0}, smuio_base, {7, 9, 0}, nbio_base, &p) == AtomError::None);
    CHECK(p.start_address == 0);
    CHECK(mmio.read_count(uint64_t{nbio_base + kRomOffsetCtrl} * 4) == 0);
    ByteBuffer out(arena);
    CHECK(read_rom_port(mmio, p, out) == AtomError::None);
    CHECK(vec(out.view()) == image);
  }
  {
    RegisterModel mmio("mmio", 0x80000);
    AtomRomPort p;
    CHECK(rom_port_soc15(mmio, true, {11, 0, 0}, smuio_base, {4, 3, 0}, nbio_base, &p) == AtomError::BadArgument);    // APU
    CHECK(rom_port_soc15(mmio, false, {13, 0, 3}, smuio_base, {4, 3, 0}, nbio_base, &p) == AtomError::BadArgument);   // no port
    CHECK(rom_port_soc15(mmio, false, {11, 0, 0}, 0x7FFF0, {4, 3, 0}, nbio_base, &p) == AtomError::BadArgument);      // outside the BAR
    CHECK(rom_port_soc15(mmio, false, {11, 0, 0}, 0xFFFFFFF0u, {4, 3, 0}, nbio_base, &p) == AtomError::BadArgument);  // wraps
    CHECK(rom_port_soc15(mmio, false, {11, 0, 0}, smuio_base, {4, 3, 0}, 0x1F000, &p) == AtomError::BadArgument);     // ROM_OFFSET outside
    CHECK(mmio.accesses().empty());
  }
}

// --- disabled ROM

constexpr uint32_t d(uint32_t index) { return index * 4; }

void test_disabled_rom_amdgpu() {
  drivertest::DmaArena arena{4u << 20};
  const std::vector<uint8_t> image = make_image();

  // SI with display controllers.
  {
    RegisterModel mmio("mmio", 0x10000);
    mmio.poke(d(0x1508), 0x12);
    mmio.poke(d(0xCC), 0x105);
    mmio.poke(d(0xCE), 0x101);
    mmio.poke(d(0xC0), 0x30001);
    mmio.poke(d(0x580), 0x40);
    FakeRomBar rom;
    rom.rom = image;
    rom.enabled = [&] {
      return (mmio.peek(d(0x1508)) & 2) == 0 && (mmio.peek(d(0x580)) & 2) && (mmio.peek(d(0xCC)) & 0x101) == 0 && (mmio.peek(d(0xCE)) & 0x101) == 0 &&
             (mmio.peek(d(0xC0)) & 0x30000) == 0;
    };
    ByteBuffer out(arena);
    CHECK(read_disabled_rom_amdgpu(mmio, AtomAmdgpuRomFamily::Si, true, rom, out) == AtomError::None);
    CHECK(vec(out.view()) == image);
    CHECK(mmio.wrote_exactly({{d(0x1508), 0x10}, {d(0xCC), 0x4}, {d(0xCE), 0}, {d(0xC0), 1}, {d(0x580), 0x42},
                              {d(0x1508), 0x12}, {d(0xCC), 0x105}, {d(0xCE), 0x101}, {d(0xC0), 0x30001}, {d(0x580), 0x40}}));
    CHECK(mmio.violations().empty());
  }
  // SI without display: no VGA registers.
  {
    RegisterModel mmio("mmio", 0x10000);
    mmio.poke(d(0x1508), 0x2);
    FakeRomBar rom;
    rom.rom = image;
    ByteBuffer out(arena);
    CHECK(read_disabled_rom_amdgpu(mmio, AtomAmdgpuRomFamily::Si, false, rom, out) == AtomError::None);
    CHECK(mmio.wrote_exactly({{d(0x1508), 0}, {d(0x580), 2}, {d(0x1508), 2}, {d(0x580), 0}}));
  }
  // CIK and VI: ROM_CNTL through the SMC indirect pair.
  for (bool vi : {false, true}) {
    RegisterModel mmio("mmio", 0x10000);
    const uint32_t index = vi ? d(0x1AC) : d(0x80), data = vi ? d(0x1AD) : d(0x81);
    FakeSmcRomPort smc(mmio, index, data, {});
    smc.smc[FakeSmcRomPort::kRomCntl] = 0x100;
    mmio.poke(d(0x1508), 0x2);
    FakeRomBar rom;
    rom.rom = image;
    rom.enabled = [&] { return (mmio.peek(d(0x1508)) & 2) == 0 && (smc.smc[FakeSmcRomPort::kRomCntl] & 2); };
    ByteBuffer out(arena);
    CHECK(read_disabled_rom_amdgpu(mmio, vi ? AtomAmdgpuRomFamily::Vi : AtomAmdgpuRomFamily::Cik, false, rom, out) == AtomError::None);
    CHECK(vec(out.view()) == image);
    CHECK(smc.smc[FakeSmcRomPort::kRomCntl] == 0x100);   // restored
    CHECK(smc.smc_writes.size() == 2 && smc.smc_writes[0].second == 0x102 && smc.smc_writes[1].second == 0x100);
    CHECK(mmio.peek(d(0x1508)) == 2);
  }
  // The copy fails, or the copy is no image: registers restored either way.
  {
    RegisterModel mmio("mmio", 0x10000);
    mmio.poke(d(0x1508), 0x2);
    FakeRomBar rom;
    rom.enabled = [] { return false; };
    ByteBuffer out(arena);
    CHECK(read_disabled_rom_amdgpu(mmio, AtomAmdgpuRomFamily::Si, false, rom, out) == AtomError::NoImage);
    CHECK(mmio.peek(d(0x1508)) == 2 && mmio.peek(d(0x580)) == 0);
    rom.enabled = [] { return true; };
    rom.rom.assign(0x200, 0);
    CHECK(read_disabled_rom_amdgpu(mmio, AtomAmdgpuRomFamily::Si, false, rom, out) == AtomError::NoRomSignature);
    CHECK(out.size() == 0);
    CHECK(mmio.peek(d(0x1508)) == 2 && mmio.peek(d(0x580)) == 0);
  }
  // Registers beyond the BAR: nothing touched.
  {
    RegisterModel mmio("mmio", 0x1000);
    FakeRomBar rom;
    rom.rom = image;
    ByteBuffer out(arena);
    CHECK(read_disabled_rom_amdgpu(mmio, AtomAmdgpuRomFamily::Si, true, rom, out) == AtomError::BadArgument);
    CHECK(mmio.accesses().empty() && rom.copies == 0);
  }
}

// Runs a radeon sequence with every register preset to `preset` (so that cleared and set bits both show) and returns the writes.
struct RadeonRun {
  AtomError error;
  std::vector<RegisterModel::Write> writes;
  uint32_t copies;
  bool restored;
};

RadeonRun run_radeon(const AtomRadeonRomFacts& facts, const std::vector<uint32_t>& registers, uint32_t preset, std::vector<uint8_t> rom_bytes,
                     bool spll_ready = true) {
  drivertest::DmaArena arena{4u << 20};
  drivertest::FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000);
  for (uint32_t r : registers) mmio.poke(r, preset);
  mmio.poke(0x60C, spll_ready ? 0x2 : 0x0);
  mmio.define(0x60C).read_only(~uint64_t{0});
  FakeRomBar rom;
  rom.rom = std::move(rom_bytes);
  ByteBuffer out(arena);
  RadeonRun run;
  run.error = read_disabled_rom_radeon(mmio, facts, rom, time, out);
  run.writes = mmio.writes();
  run.copies = rom.copies;
  run.restored = true;
  for (uint32_t r : registers) run.restored &= mmio.peek(r) == preset;
  if (run.error != AtomError::None) CHECK(out.size() == 0);
  if (!spll_ready) CHECK(time.total_delay_us() >= kSpllPollTimeoutUs);
  return run;
}

bool writes_are(const std::vector<RegisterModel::Write>& got, const std::vector<RegisterModel::Write>& wanted) {
  if (got.size() != wanted.size()) return false;
  for (size_t i = 0; i < got.size(); ++i)
    if (got[i].offset != wanted[i].offset || got[i].value != wanted[i].value) return false;
  return true;
}

// The change list, then the same registers with the preset written back.
std::vector<RegisterModel::Write> change_restore(const std::vector<RegisterModel::Write>& changes, uint32_t preset) {
  std::vector<RegisterModel::Write> all = changes;
  for (const auto& w : changes) all.push_back({w.offset, preset});
  return all;
}

void test_disabled_rom_radeon() {
  const std::vector<uint8_t> image = make_image();
  const uint32_t P = 0xA5A5A5A5u;   // bits 1, 3 clear... mixed: lets both clears and sets show
  const uint32_t Q = 0x5A5A5A5Au;

  {
    AtomRadeonRomFacts f;
    f.family = AtomRadeonRomFamily::Barts;
    for (uint32_t preset : {P, Q}) {
      const RadeonRun r = run_radeon(f, {0x5420, 0x330, 0x338, 0x300, 0x1600}, preset, image);
      CHECK(r.error == AtomError::None && r.restored && r.copies == 1);
      CHECK(writes_are(r.writes, change_restore({{0x5420, preset & ~2u}, {0x330, preset & ~0x101u}, {0x338, preset & ~0x101u},
                                                 {0x300, preset & ~0x30000u}, {0x1600, preset | 2u}}, preset)));
    }
    f.has_display = false;
    const RadeonRun r = run_radeon(f, {0x5420, 0x1600}, P, image);
    CHECK(writes_are(r.writes, change_restore({{0x5420, P & ~2u}, {0x1600, P | 2u}}, P)));
  }
  {
    AtomRadeonRomFacts f;
    f.family = AtomRadeonRomFamily::R700;
    const RadeonRun r = run_radeon(f, {0xC40, 0x5420, 0x330, 0x338, 0x300, 0x1600}, Q, image);
    CHECK(r.error == AtomError::None && r.restored);
    CHECK(writes_are(r.writes, change_restore({{0xC40, Q & ~(1u << 21)}, {0x5420, Q & ~2u}, {0x330, Q & ~0x101u}, {0x338, Q & ~0x101u},
                                               {0x300, Q & ~0x30000u}, {0x1600, Q | 2u}}, Q)));
    // RV730: SPLL bypass before ROM_CNTL, SCK_OVERWRITE cleared; on restore the SPLL first.
    f.rv730 = true;
    const RadeonRun v = run_radeon(f, {0xC40, 0x5420, 0x330, 0x338, 0x300, 0x1600, 0x600}, Q, image);
    CHECK(v.error == AtomError::None && v.restored);
    CHECK(writes_are(v.writes, {{0xC40, Q & ~(1u << 21)}, {0x5420, Q & ~2u}, {0x330, Q & ~0x101u}, {0x338, Q & ~0x101u}, {0x300, Q & ~0x30000u},
                                {0x600, Q | 8u}, {0x1600, Q & ~2u},
                                {0x600, Q},
                                {0xC40, Q}, {0x5420, Q}, {0x330, Q}, {0x338, Q}, {0x300, Q}, {0x1600, Q}}));
    // The SPLL never reports the change: bounded wait, no copy, everything restored.
    const RadeonRun t = run_radeon(f, {0xC40, 0x5420, 0x330, 0x338, 0x300, 0x1600, 0x600}, Q, image, false);
    CHECK(t.error == AtomError::Timeout && t.restored && t.copies == 0);
    CHECK(writes_are(t.writes, {{0xC40, Q & ~(1u << 21)}, {0x5420, Q & ~2u}, {0x330, Q & ~0x101u}, {0x338, Q & ~0x101u}, {0x300, Q & ~0x30000u},
                                {0x600, Q | 8u}, {0x600, Q},
                                {0xC40, Q}, {0x5420, Q}, {0x330, Q}, {0x338, Q}, {0x300, Q}, {0x1600, Q}}));
  }
  {
    AtomRadeonRomFacts f;
    f.family = AtomRadeonRomFamily::R600;
    const std::vector<uint32_t> regs = {0xC40, 0x5420, 0x330, 0x338, 0x300, 0x1600, 0x618, 0x718, 0x71C, 0x720, 0x724, 0x710};
    for (uint32_t preset : {P, Q}) {
      const RadeonRun r = run_radeon(f, regs, preset, image);
      CHECK(r.error == AtomError::None && r.restored);
      CHECK(writes_are(r.writes, change_restore({{0xC40, preset & ~(1u << 21)}, {0x5420, preset & ~2u}, {0x330, preset & ~0x101u},
                                                 {0x338, preset & ~0x101u}, {0x300, preset & ~0x30000u},
                                                 {0x1600, (preset & 0x0FFFFFFFu) | 0x10000000u | 2u}, {0x618, preset & ~0x800u},
                                                 {0x718, preset & ~0x400u}, {0x71C, preset & ~0x400u}, {0x720, preset & ~0x400u},
                                                 {0x724, preset & ~0x400u}, {0x710, preset | 0x400u}}, preset)));
    }
  }
  {
    AtomRadeonRomFacts f;
    f.family = AtomRadeonRomFamily::Avivo;
    const RadeonRun r = run_radeon(f, {0x1C0, 0x19C, 0x1A0, 0x198, 0xC40, 0x4C, 0x330, 0x338, 0x300}, P, image);
    CHECK(r.error == AtomError::None && r.restored);
    CHECK(writes_are(r.writes, change_restore({{0x1C0, (P & 0x00FFFFFFu) | 0x0C000000u}, {0x19C, 0}, {0x1A0, 0}, {0x198, 0},
                                               {0xC40, P & ~(1u << 21)}, {0x4C, P & ~4u}, {0x330, P & ~0x101u}, {0x338, P & ~0x101u},
                                               {0x300, P & ~0x30000u}}, P)));
  }
  {
    AtomRadeonRomFacts f;
    f.family = AtomRadeonRomFamily::Legacy;
    // PCI, one CRTC, not QY.
    RadeonRun r = run_radeon(f, {0x1C0, 0xC40, 0x30, 0x50, 0x54}, P, image);
    CHECK(r.error == AtomError::None && r.restored);
    CHECK(writes_are(r.writes, change_restore({{0x1C0, (P & 0x00FFFFFFu) | 0x0C000000u}, {0xC40, P & ~(1u << 21)}, {0x30, P & ~(1u << 12)},
                                               {0x50, (P & ~(1u << 25)) | (1u << 26) | (1u << 24)},
                                               {0x54, (P & ~(1u << 15)) | (1u << 11) | (1u << 10)}}, P)));
    // PCIe, two CRTCs, QY.
    f.pcie = true;
    f.dual_crtc = true;
    f.device_id = 0x5159;
    r = run_radeon(f, {0x1C0, 0xC40, 0x4C, 0x50, 0x3F8, 0x54, 0x288}, Q, image);
    CHECK(r.error == AtomError::None && r.restored);
    CHECK(writes_are(r.writes, change_restore({{0x1C0, (Q & 0x00FFFFFFu) | 0x0C000000u}, {0xC40, Q & ~(1u << 21)}, {0x4C, Q & ~4u},
                                               {0x50, (Q & ~(1u << 25)) | (1u << 26) | (1u << 24)}, {0x3F8, (Q & ~(1u << 25)) | (1u << 26)},
                                               {0x54, (Q & ~(1u << 15)) | (1u << 11) | (1u << 10)}, {0x288, Q & ~4u}}, Q)));
  }
  {
    // A ROM without 55 AA, an IGP, and a BAR too small for the sequence.
    AtomRadeonRomFacts f;
    f.family = AtomRadeonRomFamily::Barts;
    std::vector<uint8_t> bad = image;
    bad[0] = 0;
    const RadeonRun r = run_radeon(f, {0x5420, 0x330, 0x338, 0x300, 0x1600}, P, bad);
    CHECK(r.error == AtomError::NoRomSignature && r.restored);
    // radeon accepts any image with 55 AA here (7.2 is fetch_image's).
    std::vector<uint8_t> loose = {0x55, 0xAA, 0x01};
    CHECK(run_radeon(f, {0x5420}, P, loose).error == AtomError::None);
    f.family = AtomRadeonRomFamily::Igp;
    CHECK(run_radeon(f, {}, P, image).error == AtomError::BadArgument);

    drivertest::DmaArena arena{1u << 20};
    drivertest::FakeDriverTime time;
    RegisterModel small("mmio", 0x1000);
    FakeRomBar rom;
    rom.rom = image;
    ByteBuffer out(arena);
    f.family = AtomRadeonRomFamily::Barts;
    CHECK(read_disabled_rom_radeon(small, f, rom, time, out) == AtomError::BadArgument);
    CHECK(small.accesses().empty() && rom.copies == 0);
  }
}

}  // namespace

int main() {
  test_order();
  test_fetch_image();
  test_vfct();
  test_atrm_and_vram();
  test_rom_port_si_cik_vi();
  test_rom_port_soc15();
  test_disabled_rom_amdgpu();
  test_disabled_rom_radeon();
  if (g_failed) {
    printf("AmdAtomFetchTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomFetchTest: all passed\n");
  return 0;
}
