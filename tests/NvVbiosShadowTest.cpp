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

// NvVbiosShadow: the shadow sources (PROM window with the shadow bit and the IFR header, PRAMIN with the VGA window and its fall-back,
// ACPI fast and slow, copies the platform gives), the score of an image chain, and the choice among sources with thresholds and ties
// (docs/Hardware/Nvidia/VideoBios.md sections 5 and 6). Truncated and bit-flipped images through a view source.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosBar0.hpp"
#include "FakeNvVbiosImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosShadow.hpp"

using namespace hardware::nv_vbios;
using nvvbiostest::FakeBar0;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// A PC-AT image of `units` x 512 bytes (checksum right unless `bad_sum`), optionally followed by an FWSEC image (last).
VbiosBuilder chain(uint16_t units, bool bad_sum, bool fwsec) {
  VbiosBuilder b(size_t{units} * 512 + (fwsec ? 1024 : 0));
  b.image(0, units, kImageTypePcAt, !fwsec);
  for (size_t i = 0x100; i < size_t{units} * 512; i += 7) b.u8(i, static_cast<uint8_t>(i * 13));
  b.fix_checksum(0, size_t{units} * 512, 0x10);
  if (bad_sum) b.u8(0x11, static_cast<uint8_t>(b.rom[0x11] + 1));
  if (fwsec) b.image(size_t{units} * 512, 2, kImageTypeFwsec, true);
  return b;
}

std::vector<uint8_t> buffer(size_t n = 0x100000) { return std::vector<uint8_t>(n, 0); }
ByteView view(std::vector<uint8_t>& v) { return ByteView(v.data(), v.size()); }

class FakeAcpi final : public INvVbiosAcpiRom {
 public:
  explicit FakeAcpi(std::vector<uint8_t> rom) : rom_(std::move(rom)) {}
  bool present = true;
  uint32_t refuse_above = 0;   // a request larger than this returns 0 (0 = no limit)
  std::vector<uint32_t> calls;
  bool available() override { return present; }
  uint32_t call(uint32_t offset, ByteView out) override {
    calls.push_back(static_cast<uint32_t>(out.size()));
    if (refuse_above != 0 && out.size() > refuse_above) return 0;
    uint32_t n = 0;
    for (uint8_t& b : out) {
      if (offset + n >= rom_.size()) break;
      b = rom_[offset + n];
      ++n;
    }
    return n;
  }

 private:
  std::vector<uint8_t> rom_;
};

void test_policy_table() {
  CHECK(shadow_policy(NvVbiosShadowKind::OpenFirmware).ignore_checksum);
  CHECK(shadow_policy(NvVbiosShadowKind::Pramin).read_write);
  CHECK(!shadow_policy(NvVbiosShadowKind::Prom).read_write && shadow_policy(NvVbiosShadowKind::Prom).threshold == 0);
  CHECK(shadow_policy(NvVbiosShadowKind::AcpiFast).require_checksum);
  CHECK(shadow_policy(NvVbiosShadowKind::AcpiSlow).threshold == 4 && !shadow_policy(NvVbiosShadowKind::AcpiSlow).require_checksum);
  CHECK(shadow_policy(NvVbiosShadowKind::PciRom).threshold == 1);
  CHECK(shadow_policy(NvVbiosShadowKind::Platform).threshold == 1);
  CHECK(pci_config_mirror(0x04) == 0x001800 && pci_config_mirror(0x10) == 0x088000 && pci_config_mirror(0x166) == 0x088000);
  CHECK(pci_config_mirror(0x180) == 0x092000 && pci_config_mirror(0x194) == 0x088000);
}

void test_scores() {
  std::vector<uint8_t> work = buffer();
  {
    VbiosBuilder b = chain(8, false, false);
    NvVbiosViewSource s(NvVbiosShadowKind::PciRom, b.view());
    const NvVbiosShadowScore score = score_source(s, view(work));
    CHECK(score.score == 4 && score.images == 1 && score.bytes == 8 * 512 && !score.bad_checksum);
    CHECK(work[0] == 0x55 && work[1] == 0xaa && work[4095] == b.rom[4095]);
  }
  {
    VbiosBuilder b = chain(8, true, false);
    NvVbiosViewSource prom_like(NvVbiosShadowKind::Prom, b.view());
    CHECK(score_source(prom_like, view(work)).score == 2);
    NvVbiosViewSource rw(NvVbiosShadowKind::Pramin, b.view());
    CHECK(score_source(rw, view(work)).score == 3);
    NvVbiosViewSource of(NvVbiosShadowKind::OpenFirmware, b.view());
    CHECK(score_source(of, view(work)).score == 4);   // checksum ignored
    NvVbiosViewSource fast(NvVbiosShadowKind::AcpiFast, b.view());
    const NvVbiosShadowScore rejected = score_source(fast, view(work));
    CHECK(rejected.score == 0 && rejected.bad_checksum);
  }
  {
    VbiosBuilder b = chain(8, false, true);   // PC-AT + FWSEC (last)
    NvVbiosViewSource s(NvVbiosShadowKind::Prom, b.view());
    const NvVbiosShadowScore score = score_source(s, view(work));
    CHECK(score.score == 8 && score.images == 2 && score.bytes == 8 * 512 + 1024);
  }
  {
    // The chain stops at the first image that does not fit in the source.
    VbiosBuilder b = chain(8, false, true);
    std::vector<uint8_t> cut(b.rom.begin(), b.rom.begin() + 8 * 512 + 600);
    NvVbiosViewSource s(NvVbiosShadowKind::Prom, ConstByteView(cut.data(), cut.size()));
    CHECK(score_source(s, view(work)).score == 4);
    // And at a buffer too small for the first image.
    std::vector<uint8_t> small(1024, 0);
    NvVbiosViewSource full(NvVbiosShadowKind::Prom, b.view());
    CHECK(score_source(full, view(small)).score == 0);
  }
  {
    // A source with no bytes is not tried; an image whose type is 0x70 ends the chain whatever its flag says.
    NvVbiosViewSource empty(NvVbiosShadowKind::Platform, ConstByteView());
    CHECK(score_source(empty, view(work)).score == 0);
    VbiosBuilder b(8 * 512 + 1024 + 1024);
    b.image(0, 8, kImageTypePcAt, false);
    b.fix_checksum(0, 8 * 512, 0x10);
    b.image(8 * 512, 2, kImageTypeNbsi, false);
    b.image(8 * 512 + 1024, 2, kImageTypeFwsec, true);
    NvVbiosViewSource s(NvVbiosShadowKind::Prom, b.view());
    CHECK(score_source(s, view(work)).score == 8);
  }
}

void test_acpi() {
  std::vector<uint8_t> work = buffer();
  VbiosBuilder good = chain(24, false, false);   // 12 KiB
  {
    FakeAcpi acpi(good.rom);
    NvVbiosAcpiSource fast(acpi, true);
    CHECK(fast.kind() == NvVbiosShadowKind::AcpiFast);
    CHECK(score_source(fast, view(work)).score == 4);
    // One call for the header, one for the rest of the image.
    CHECK(acpi.calls.size() == 2 && acpi.calls[0] == 0x1000 && acpi.calls[1] == 24 * 512 - 0x1000);
  }
  {
    FakeAcpi acpi(good.rom);
    acpi.refuse_above = 4096;
    NvVbiosAcpiSource fast(acpi, true), slow(acpi, false);
    CHECK(score_source(fast, view(work)).score == 0);   // large reads refused
    acpi.calls.clear();
    CHECK(score_source(slow, view(work)).score == 4);
    bool all_small = !acpi.calls.empty();
    for (uint32_t c : acpi.calls) all_small = all_small && c <= 4096;
    CHECK(all_small && acpi.calls.size() == 3);
  }
  {
    FakeAcpi acpi(good.rom);
    acpi.present = false;
    NvVbiosAcpiSource slow(acpi, false);
    CHECK(score_source(slow, view(work)).score == 0 && acpi.calls.empty());
  }
}

void test_choice() {
  std::vector<uint8_t> work = buffer(), best = buffer();
  VbiosBuilder good = chain(8, false, false), bad = chain(8, true, false), other = chain(16, false, false);
  {
    // A tie: the earlier source (PRAMIN before PROM) wins, whatever the array order.
    NvVbiosViewSource prom(NvVbiosShadowKind::Prom, other.view()), pramin(NvVbiosShadowKind::Pramin, good.view());
    INvVbiosRomSource* sources[] = {&prom, &pramin};
    const NvVbiosShadowResult r = choose_shadow(ArrayView<INvVbiosRomSource* const>(sources, 2), view(work), view(best));
    CHECK(r.found && r.kind == NvVbiosShadowKind::Pramin && r.score.score == 4 && r.image().size() == 8 * 512);
    CHECK(r.tried[static_cast<int>(NvVbiosShadowKind::Prom)] && r.scores[static_cast<int>(NvVbiosShadowKind::Prom)] == 4);
    CHECK(best[0] == 0x55 && r.image().data() == best.data());
  }
  {
    // PCI ROM (threshold 1) is skipped once something scored; ACPI slow (threshold 4) is tried while the best is below 4.
    FakeAcpi acpi(good.rom);
    NvVbiosAcpiSource slow(acpi, false);
    NvVbiosViewSource prom(NvVbiosShadowKind::Prom, bad.view()), pci(NvVbiosShadowKind::PciRom, good.view());
    INvVbiosRomSource* sources[] = {&pci, &slow, &prom};
    const NvVbiosShadowResult r = choose_shadow(ArrayView<INvVbiosRomSource* const>(sources, 3), view(work), view(best));
    CHECK(r.found && r.kind == NvVbiosShadowKind::AcpiSlow && r.score.score == 4);
    CHECK(r.tried[static_cast<int>(NvVbiosShadowKind::AcpiSlow)] && !r.tried[static_cast<int>(NvVbiosShadowKind::PciRom)]);
  }
  {
    // With a good PROM, ACPI slow is not tried.
    FakeAcpi acpi(good.rom);
    NvVbiosAcpiSource slow(acpi, false);
    NvVbiosViewSource prom(NvVbiosShadowKind::Prom, good.view());
    INvVbiosRomSource* sources[] = {&slow, &prom};
    const NvVbiosShadowResult r = choose_shadow(ArrayView<INvVbiosRomSource* const>(sources, 2), view(work), view(best));
    CHECK(r.kind == NvVbiosShadowKind::Prom && !r.tried[static_cast<int>(NvVbiosShadowKind::AcpiSlow)] && acpi.calls.empty());
  }
  {
    // Nothing anywhere: no VBIOS. A user override reads only the named source.
    NvVbiosViewSource empty(NvVbiosShadowKind::Prom, ConstByteView()), pci(NvVbiosShadowKind::PciRom, good.view());
    INvVbiosRomSource* none[] = {&empty};
    CHECK(!choose_shadow(ArrayView<INvVbiosRomSource* const>(none, 1), view(work), view(best)).found);
    NvVbiosViewSource prom(NvVbiosShadowKind::Prom, good.view());
    INvVbiosRomSource* sources[] = {&prom, &pci};
    const NvVbiosShadowResult r =
        choose_shadow(ArrayView<INvVbiosRomSource* const>(sources, 2), view(work), view(best), NvVbiosShadowKind::PciRom);
    CHECK(r.found && r.kind == NvVbiosShadowKind::PciRom && !r.tried[static_cast<int>(NvVbiosShadowKind::Prom)]);
  }
  {
    // A result buffer too small for the winner: the copy is not kept.
    std::vector<uint8_t> tiny(100, 0);
    NvVbiosViewSource prom(NvVbiosShadowKind::Prom, good.view());
    INvVbiosRomSource* sources[] = {&prom};
    CHECK(!choose_shadow(ArrayView<INvVbiosRomSource* const>(sources, 1), view(work), view(tiny)).found);
  }
}

void test_prom() {
  std::vector<uint8_t> work = buffer();
  VbiosBuilder good = chain(8, false, false);
  {
    FakeBar0 bar0;
    bar0.flash = good.rom;
    bar0.poke(0x088050, 0x3);
    NvVbiosPromSource prom(bar0, 0x94);
    CHECK(score_source(prom, view(work)).score == 4);
    CHECK(prom.rom_offset() == 0 && prom.ifr_version() == 0);
    // Shadow bit cleared, then set again.
    const std::vector<uint64_t> w = bar0.writes_to(0x088050);
    CHECK(w.size() == 2 && w[0] == 0x2 && w[1] == 0x3 && bar0.peek(0x088050) == 0x3);
    // Only 32-bit reads of the window.
    bool all32 = true;
    for (const auto& a : bar0.accesses())
      if (a.offset >= 0x300000 && a.offset < 0x400000) all32 = all32 && a.bytes == 4;
    CHECK(all32 && bar0.prom_reads > 0);
  }
  {
    FakeBar0 bar0;
    bar0.flash = good.rom;
    NvVbiosPromSource nv04(bar0, 0x04);
    CHECK(nv04.begin());
    nv04.end();
    CHECK(bar0.writes_to(0x001850).size() == 2);
    // NV4x IGPs have no PROM window: nothing is touched.
    NvVbiosPromSource igp(bar0, 0x4c), c61(bar0, 0x67);
    const size_t before = bar0.accesses().size();
    CHECK(!igp.begin() && !c61.begin() && bar0.accesses().size() == before);
    NvVbiosPromSource nv4b(bar0, 0x4b);
    CHECK(nv4b.begin());
    nv4b.end();
  }
  auto ifr_flash = [&](uint8_t version, uint32_t rom_at) {
    VbiosBuilder f(rom_at + good.rom.size());
    f.u32(0, kIfrSignature);
    f.u32(4, (0x40u << 16) | (uint32_t{version} << 8));   // fixed size 0x40
    if (version != 3) f.u32(0x40 + 4, rom_at);
    for (size_t i = 0; i < good.rom.size(); ++i) f.u8(rom_at + i, good.rom[i]);
    return f;
  };
  for (uint8_t version : {uint8_t{1}, uint8_t{2}}) {
    FakeBar0 bar0;
    bar0.flash = ifr_flash(version, 0x2002).rom;   // an unaligned ROM offset is read byte by byte from aligned words
    NvVbiosPromSource prom(bar0, 0x162);
    CHECK(score_source(prom, view(work)).score == 4 && prom.rom_offset() == 0x2002 && prom.ifr_version() == version);
    CHECK(work[0] == 0x55 && work[100] == good.rom[100]);
  }
  {
    // Version 3: total size at +8, flash status offset there, RFRD directory 4 KiB further, ROM offset at directory + 8.
    VbiosBuilder f = ifr_flash(3, 0x8000);
    f.u32(8, 0x1000);
    f.u32(0x1000, 0x3000);
    f.u32(0x4000, kRfrdSignature);
    f.u32(0x4008, 0x8000);
    FakeBar0 bar0;
    bar0.flash = f.rom;
    NvVbiosPromSource prom(bar0, 0x172);
    CHECK(score_source(prom, view(work)).score == 4 && prom.rom_offset() == 0x8000 && prom.ifr_version() == 3);
    // Broken directories: no RFRD, an unaligned offset, no 0xAA55 there; the shadow bit is restored each time.
    VbiosBuilder g = f;
    g.u32(0x4000, 0);
    bar0.flash = g.rom;
    NvVbiosPromSource a(bar0, 0x172);
    CHECK(!a.begin());
    g = f;
    g.u32(0x4008, 0x8002);
    bar0.flash = g.rom;
    NvVbiosPromSource b(bar0, 0x172);
    CHECK(!b.begin());
    g = f;
    g.u32(0x4008, 0x6000);
    bar0.flash = g.rom;
    NvVbiosPromSource c(bar0, 0x172);
    CHECK(!c.begin());
    g = f;
    g.u32(4, (0x40u << 16) | (7u << 8));   // unknown IFR version
    bar0.flash = g.rom;
    NvVbiosPromSource d(bar0, 0x172);
    CHECK(!d.begin());
    g = f;
    g.u32(8, 0xffffd);                      // total size past the window and unaligned
    bar0.flash = g.rom;
    NvVbiosPromSource e(bar0, 0x172);
    CHECK(!e.begin());
    CHECK((bar0.peek(0x088050) & 1) == 1);
  }
}

void test_pramin() {
  std::vector<uint8_t> work = buffer();
  VbiosBuilder good = chain(8, true, false);   // read-write source: a bad checksum still scores 3
  {
    FakeBar0 bar0;
    bar0.vram.assign(0x400000, 0);
    for (size_t i = 0; i < good.rom.size(); ++i) bar0.vram[0x300000 + i] = good.rom[i];
    bar0.poke(0x619f04, 0x3000u | 0x8 | 0x1);   // VRAM 0x300000 (bits 31:8 = address >> 8), enabled
    bar0.poke(0x001700, 0x1234);
    bar0.poke(0x00154c, 0x4);   // G94: display present
    NvVbiosPraminSource pramin(bar0, 0x94);
    CHECK(score_source(pramin, view(work)).score == 3);
    CHECK(pramin.vram_address() == 0x300000 && !pramin.used_fallback());
    const std::vector<uint64_t> w = bar0.writes_to(0x001700);
    CHECK(w.size() == 2 && w[0] == 0x30 && w[1] == 0x1234);
    CHECK(bar0.pramin_reads > 0);
  }
  {
    // Address 0: nouveau's fall-back at (0x001700 << 16) + 0xf0000.
    FakeBar0 bar0;
    bar0.vram.assign(0x400000, 0);
    for (size_t i = 0; i < good.rom.size(); ++i) bar0.vram[0x2f0000 + i] = good.rom[i];
    bar0.poke(0x619f04, 0x9);
    bar0.poke(0x001700, 0x20);
    bar0.poke(0x00154c, 0x4);
    NvVbiosPraminSource pramin(bar0, 0xa8);
    CHECK(score_source(pramin, view(work)).score == 3 && pramin.used_fallback() && pramin.vram_address() == 0x2f0000);
    CHECK(bar0.peek(0x001700) == 0x20);
  }
  {
    // GV100+ use 0x625f04.
    FakeBar0 bar0;
    bar0.vram.assign(0x200000, 0);
    for (size_t i = 0; i < good.rom.size(); ++i) bar0.vram[0x100000 + i] = good.rom[i];
    bar0.poke(0x625f04, 0x1000u | 0x9);
    bar0.poke(0x619f04, 0);
    NvVbiosPraminSource pramin(bar0, 0x164);
    CHECK(score_source(pramin, view(work)).score == 3);
  }
  {
    FakeBar0 bar0;
    NvVbiosPraminSource nv40(bar0, 0x40);
    CHECK(!nv40.begin());
    bar0.poke(0x619f04, 0x1);   // not enabled
    NvVbiosPraminSource a(bar0, 0x50);
    CHECK(!a.begin());
    bar0.poke(0x619f04, 0xa);   // enabled, system memory
    NvVbiosPraminSource b(bar0, 0x50);
    CHECK(!b.begin());
    bar0.poke(0x619f04, 0x9);
    bar0.poke(0x022500, 0x1);   // GF100: display fused off
    NvVbiosPraminSource c(bar0, 0xc0);
    CHECK(!c.begin());
    bar0.poke(0x00154c, 0x0);   // G84: display "present" bit clear
    NvVbiosPraminSource d(bar0, 0x86);
    CHECK(!d.begin());
    bar0.poke(0x021c04, 0x1);   // GM107 - Turing
    NvVbiosPraminSource e(bar0, 0x117);
    CHECK(!e.begin());
    bar0.poke(0x820c04, 0x1);   // GA100+
    NvVbiosPraminSource f(bar0, 0x172);
    CHECK(!f.begin());
    CHECK(bar0.writes_to(0x001700).empty());
    // Reads past the 1 MiB window or before begin() fail.
    std::vector<uint8_t> four(4, 0);
    CHECK(!f.read(0, view(four)));
  }
}

void test_truncation_and_flips() {
  std::vector<uint8_t> work = buffer();
  VbiosBuilder b = chain(8, false, true);
  for (size_t n = 0; n <= b.rom.size(); n += 61) {
    NvVbiosViewSource s(NvVbiosShadowKind::Prom, ConstByteView(b.rom.data(), n));
    const NvVbiosShadowScore score = score_source(s, view(work));
    CHECK(score.score <= 8 && score.bytes <= n);
  }
  for (size_t byte = 0; byte < 0x80; ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> f = b.rom;
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      NvVbiosViewSource s(NvVbiosShadowKind::Prom, ConstByteView(f.data(), f.size()));
      const NvVbiosShadowScore score = score_source(s, view(work));
      CHECK(score.score <= 8 && score.bytes <= f.size());
    }
  }
}

}  // namespace

int main() {
  test_policy_table();
  test_scores();
  test_acpi();
  test_choice();
  test_prom();
  test_pramin();
  test_truncation_and_flips();
  if (g_failed != 0) {
    printf("NvVbiosShadowTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosShadowTest: all passed\n");
  return 0;
}
