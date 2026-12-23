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

// Radeon video BIOS (RadeonKmsCore/AmdRadeonBios) against docs/Hardware/AMD/RadeonKmsCore.md 7.2, 7.3 and 7.5: the source order, the
// image checks (with every truncation and single-bit flips of a valid image), the disabled-ROM register procedure of each chip class
// (saved, changed, read, restored, in order), the RV730 SPLL waits and their time-out, the posted test and the scratch registers.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include <vector>
#include "FakeAmdRadeonBios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdRadeonChip chip(Family family, uint32_t flags = flag::kPcie, uint16_t device = 0x1234) { return AmdRadeonChip(family, flags, device); }

void image_checks() {
  const std::vector<uint8_t> atom = make_bios_image(true);
  BiosImageInfo info;
  CHECK(check_bios_image(ConstByteView(atom.data(), atom.size()), &info) == BiosCheck::Ok);
  CHECK(info.kind == BiosKind::Atom && info.pci_data_offset == 0x1c0 && info.header_offset == 0x100);
  std::vector<uint8_t> mota = atom;
  mota[0x104] = 'M'; mota[0x105] = 'O'; mota[0x106] = 'T'; mota[0x107] = 'A';
  CHECK(check_bios_image(ConstByteView(mota.data(), mota.size()), &info) == BiosCheck::Ok && info.kind == BiosKind::Atom);
  const std::vector<uint8_t> combios = make_bios_image(false);
  CHECK(check_bios_image(ConstByteView(combios.data(), combios.size()), &info) == BiosCheck::Ok && info.kind == BiosKind::Combios);

  std::vector<uint8_t> bad = atom;
  bad[1] = 0xab;
  CHECK(check_bios_image(ConstByteView(bad.data(), bad.size()), &info) == BiosCheck::NoSignature);
  bad = atom;
  bad[0x1c0 + 0x14] = 3;   // EFI code type
  CHECK(check_bios_image(ConstByteView(bad.data(), bad.size()), &info) == BiosCheck::NotX86Code);
  bad = atom;
  bad[0x48] = 0; bad[0x49] = 0;
  CHECK(check_bios_image(ConstByteView(bad.data(), bad.size()), &info) == BiosCheck::NoHeader);
  bad = atom;
  bad[0x18] = 0xff; bad[0x19] = 0xff;   // PCI data pointer far outside
  CHECK(check_bios_image(ConstByteView(bad.data(), bad.size()), &info) == BiosCheck::Truncated);
  bad = atom;
  bad[0x48] = 0xfe; bad[0x49] = 0x01;   // header + 4 + 4 beyond the 0x200-byte image
  CHECK(check_bios_image(ConstByteView(bad.data(), bad.size()), &info) == BiosCheck::Truncated);
  CHECK(check_bios_image(ConstByteView(), &info) == BiosCheck::NoSignature);

  // Every truncation: never Ok before the last byte the checks read, never out of bounds (ASan watches).
  for (size_t length = 0; length < atom.size(); ++length) {
    const BiosCheck check = check_bios_image(ConstByteView(atom.data(), length), &info);
    CHECK((check == BiosCheck::Ok) == (length >= 0x1d5));
  }
  // Every single-bit flip: an answer, and never a read outside the image.
  uint32_t ok = 0;
  for (size_t byte = 0; byte < atom.size(); ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = atom;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      ok += check_bios_image(ConstByteView(flipped.data(), flipped.size()), &info) == BiosCheck::Ok;
    }
  }
  CHECK(ok > 0);
  CHECK(bios_check_name(BiosCheck::NoHeader)[0] == 'n' && bios_source_name(BiosSource::Vfct)[5] == 'V');
}

void put32(std::vector<uint8_t>& v, size_t at, uint32_t value) {
  for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(value >> (8 * i));
}

void add_record(std::vector<uint8_t>& table, uint32_t bus, uint32_t dev, uint32_t fn, uint16_t vendor, uint16_t device, uint32_t length, uint8_t fill) {
  const size_t at = table.size();
  table.resize(at + 28 + length, fill);
  put32(table, at, bus);
  put32(table, at + 4, dev);
  put32(table, at + 8, fn);
  table[at + 12] = static_cast<uint8_t>(vendor);
  table[at + 13] = static_cast<uint8_t>(vendor >> 8);
  table[at + 14] = static_cast<uint8_t>(device);
  table[at + 15] = static_cast<uint8_t>(device >> 8);
  for (int i = 16; i < 24; ++i) table[at + i] = 0;
  put32(table, at + 24, length);
}

void vfct() {
  std::vector<uint8_t> table(76, 0);
  table[0] = 'V'; table[1] = 'F'; table[2] = 'C'; table[3] = 'T';
  put32(table, 0x34, 76);
  add_record(table, 1, 0, 0, 0x1002, 0x6798, 0x40, 0x11);     // another device on bus 1
  add_record(table, 3, 0, 0, 0x10de, 0x6799, 0x40, 0x22);     // another vendor
  add_record(table, 3, 0, 1, 0x1002, 0x6799, 0x40, 0x33);     // another function
  add_record(table, 3, 0, 0, 0x1002, 0x6799, 0x80, 0x44);     // this one
  put32(table, 4, static_cast<uint32_t>(table.size()));
  ConstByteView image;
  CHECK(find_in_vfct(ConstByteView(table.data(), table.size()), PciLocation{3, 0, 0}, 0x6799, &image));
  CHECK(image.size() == 0x80 && image[0] == 0x44 && image[0x7f] == 0x44);
  CHECK(find_in_vfct(ConstByteView(table.data(), table.size()), PciLocation{1, 0, 0}, 0x6798, &image) && image.size() == 0x40 && image[0] == 0x11);
  CHECK(!find_in_vfct(ConstByteView(table.data(), table.size()), PciLocation{4, 0, 0}, 0x6799, &image));
  // An image length running past the table ends the walk; so does a cut at any length.
  for (size_t length = 0; length < table.size(); ++length) {
    const bool found = find_in_vfct(ConstByteView(table.data(), length), PciLocation{3, 0, 0}, 0x6799, &image);
    CHECK(found == (length == table.size()));
  }
  std::vector<uint8_t> lying = table;
  put32(lying, 76 + 24, 0xffffffe0);
  CHECK(!find_in_vfct(ConstByteView(lying.data(), lying.size()), PciLocation{3, 0, 0}, 0x6799, &image));
  lying = table;
  put32(lying, 0x34, 0xfffffff0);
  CHECK(!find_in_vfct(ConstByteView(lying.data(), lying.size()), PciLocation{3, 0, 0}, 0x6799, &image));
  for (size_t byte = 0; byte < table.size(); byte += 3) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = table;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      if (find_in_vfct(ConstByteView(flipped.data(), flipped.size()), PciLocation{3, 0, 0}, 0x6799, &image)) {
        CHECK(image.data() >= flipped.data() && image.data() + image.size() <= flipped.data() + flipped.size());
      }
    }
  }
}

void source_order() {
  FakeDriverTime time;
  {  // A discrete chip: ATRM first.
    RegisterModel mmio("mmio", 0x10000);
    AmdRadeonRegisterAccess access(mmio, chip(Family::Tahiti), time);
    FakeAmdRadeonBiosSources sources;
    sources.atrm_image = make_bios_image(true);
    sources.vfct_image = make_bios_image(false);
    ByteBuffer out(host_allocator());
    const BiosResult result = AmdRadeonBios::find(access, sources, out);
    CHECK(result.source == BiosSource::Atrm && result.check == BiosCheck::Ok && result.info.kind == BiosKind::Atom);
    CHECK(sources.calls == "A");
    CHECK(out.size() == sources.atrm_image.size());
  }
  {  // An image without the signature is passed over; the next source is tried.
    RegisterModel mmio("mmio", 0x10000);
    AmdRadeonRegisterAccess access(mmio, chip(Family::Tahiti), time);
    FakeAmdRadeonBiosSources sources;
    sources.atrm_image = {0x00, 0x11, 0x22};
    sources.expansion_image = make_bios_image(true);
    ByteBuffer out(host_allocator());
    const BiosResult result = AmdRadeonBios::find(access, sources, out);
    CHECK(result.source == BiosSource::ExpansionRom && result.check == BiosCheck::Ok);
    CHECK(sources.calls == "AVE");
    CHECK(mmio.accesses().empty());   // the disabled-ROM procedure did not run
  }
  {  // An IGP: no ATRM; VFCT, then the aperture.
    RegisterModel mmio("mmio", 0x10000);
    AmdRadeonRegisterAccess access(mmio, chip(Family::Kaveri, flag::kIgp | flag::kPcie), time);
    FakeAmdRadeonBiosSources sources;
    sources.atrm_image = make_bios_image(true);
    sources.aperture = make_bios_image(true);
    ByteBuffer out(host_allocator());
    const BiosResult result = AmdRadeonBios::find(access, sources, out);
    CHECK(result.source == BiosSource::IgpAperture && result.check == BiosCheck::Ok);
    CHECK(sources.calls == "VB");
    CHECK(out.size() == AmdRadeonBios::kIgpReadBytes);
  }
  {  // Nothing anywhere: every source once, the disabled-ROM read included, all registers restored.
    RegisterModel mmio("mmio", 0x10000);
    AmdRadeonRegisterAccess access(mmio, chip(Family::Barts), time);
    FakeAmdRadeonBiosSources sources;
    ByteBuffer out(host_allocator());
    const BiosResult result = AmdRadeonBios::find(access, sources, out);
    CHECK(result.source == BiosSource::None && result.check == BiosCheck::NoSignature && out.size() == 0);
    CHECK(sources.calls == "AVEEP");
  }
  {  // The disabled-ROM read finds it.
    RegisterModel mmio("mmio", 0x10000);
    AmdRadeonRegisterAccess access(mmio, chip(Family::Barts), time);
    FakeAmdRadeonBiosSources sources;
    sources.expansion_only_when_enabled = &mmio;
    sources.expansion_image = make_bios_image(true);
    mmio.poke(0x5420, 0x2);   // ROM disabled
    ByteBuffer out(host_allocator());
    const BiosResult result = AmdRadeonBios::find(access, sources, out);
    CHECK(result.source == BiosSource::DisabledRom && result.check == BiosCheck::Ok);
    CHECK(mmio.peek(0x5420) == 0x2);
  }
  {  // The platform image last; a bad one is reported with its check.
    RegisterModel mmio("mmio", 0x10000);
    AmdRadeonRegisterAccess access(mmio, chip(Family::Cedar), time);
    FakeAmdRadeonBiosSources sources;
    sources.platform_image = make_bios_image(true);
    sources.platform_image[0x1c0 + 0x14] = 1;
    ByteBuffer out(host_allocator());
    const BiosResult result = AmdRadeonBios::find(access, sources, out);
    CHECK(result.source == BiosSource::Platform && result.check == BiosCheck::NotX86Code);
  }
  {  // The aperture read cannot get its buffer.
    RegisterModel mmio("mmio", 0x10000);
    AmdRadeonRegisterAccess access(mmio, chip(Family::Kaveri, flag::kIgp | flag::kPcie), time);
    FakeAmdRadeonBiosSources sources;
    FailingAllocator failing;
    ByteBuffer out(failing);
    const BiosResult result = AmdRadeonBios::find(access, sources, out);
    CHECK(result.out_of_memory && result.source == BiosSource::None);
  }
}

using A = RegisterModel::Access;
A w(uint64_t offset, uint64_t value) { return {offset, value, 4, true}; }
A r(uint64_t offset) { return {offset, 0, 4, false}; }

bool same(const std::vector<A>& got, const std::vector<A>& wanted) {
  bool equal = got.size() == wanted.size();
  for (size_t i = 0; equal && i < got.size(); ++i) {
    equal = got[i].offset == wanted[i].offset && got[i].write == wanted[i].write && (!wanted[i].write || got[i].value == wanted[i].value);
  }
  if (!equal) for (const A& a : got) printf("  %s 0x%llx 0x%llx\n", a.write ? "w" : "r", (unsigned long long)a.offset, (unsigned long long)a.value);
  return equal;
}

// Runs the procedure with every register holding all ones (so the cleared bits show) and returns the accesses; `read` must be true.
std::vector<A> procedure(const AmdRadeonChip& c, std::vector<uint32_t> regs, uint32_t* timeouts = nullptr, uint32_t start = 0xffffffffu) {
  RegisterModel mmio("mmio", 0x10000);
  FakeDriverTime time;
  for (uint32_t reg : regs) mmio.poke(reg, start);
  mmio.poke(0x060c, 0x2);   // SPLL change done
  AmdRadeonRegisterAccess access(mmio, c, time);
  FakeAmdRadeonBiosSources sources;
  sources.expansion_image = make_bios_image(true);
  ByteBuffer out(host_allocator());
  uint32_t spll = 0;
  if (!AmdRadeonBios::read_disabled_rom(access, sources, out, &spll)) printf("FAILED: no image\n"), ++g_failed;
  if (timeouts) *timeouts = spll;
  for (uint32_t reg : regs) if (mmio.peek(reg) != start) printf("FAILED: 0x%x not restored\n", reg), ++g_failed;
  return mmio.accesses();
}

void disabled_rom() {
  const uint32_t F = 0xffffffffu;
  // Legacy, AGP, two CRTCs: BUS_CNTL at 0x30.
  CHECK(same(procedure(chip(Family::R300, flag::kAgp), {0x1c0, 0xc40, 0x30, 0x50, 0x3f8, 0x54}),
             {r(0x1c0), w(0x1c0, 0x0cffffff), r(0xc40), w(0xc40, F & ~(1u << 21)), r(0x30), w(0x30, F & ~(1u << 12)), r(0x50), w(0x50, F & ~0x02000000u),
              r(0x3f8), w(0x3f8, F & ~0x02000000u), r(0x54), w(0x54, F & ~(1u << 15)),
              w(0x1c0, F), w(0xc40, F), w(0x30, F), w(0x50, F), w(0x3f8, F), w(0x54, F)}));
  // Legacy on PCIE, single CRTC, device 0x5159 (FP2_GEN_CNTL); set bits checked from zero.
  CHECK(same(procedure(chip(Family::RV100, flag::kPcie | flag::kSingleCrtc, 0x5159), {0x1c0, 0xc40, 0x4c, 0x50, 0x288, 0x54}, nullptr, 0),
             {r(0x1c0), w(0x1c0, 0x0c000000), r(0xc40), w(0xc40, 0), r(0x4c), w(0x4c, 0), r(0x50), w(0x50, 0x05000000), r(0x288), w(0x288, 0),
              r(0x54), w(0x54, 0xc00), w(0x1c0, 0), w(0xc40, 0), w(0x4c, 0), w(0x50, 0), w(0x288, 0), w(0x54, 0)}));
  // AVIVO before R600.
  CHECK(same(procedure(chip(Family::RV515), {0x1c0, 0x19c, 0x1a0, 0x198, 0xc40, 0x4c, 0x330, 0x338, 0x300}),
             {r(0x1c0), w(0x1c0, 0x0cffffff), r(0x19c), w(0x19c, 0), r(0x1a0), w(0x1a0, 0), r(0x198), w(0x198, 0), r(0xc40), w(0xc40, F & ~(1u << 21)),
              r(0x4c), w(0x4c, F & ~4u), r(0x330), w(0x330, F & ~0x101u), r(0x338), w(0x338, F & ~0x101u), r(0x300), w(0x300, F & ~0x30000u),
              w(0x1c0, F), w(0x19c, F), w(0x1a0, F), w(0x198, F), w(0xc40, F), w(0x4c, F), w(0x330, F), w(0x338, F), w(0x300, F)}));
  // R600 to RS880 (from zero so that the set bits show).
  CHECK(same(procedure(chip(Family::RV670), {0xc40, 0x5420, 0x330, 0x338, 0x300, 0x1600, 0x618, 0x724, 0x720, 0x71c, 0x718, 0x710}, nullptr, 0),
             {r(0xc40), w(0xc40, 0), r(0x5420), w(0x5420, 0), r(0x330), w(0x330, 0), r(0x338), w(0x338, 0), r(0x300), w(0x300, 0),
              r(0x1600), w(0x1600, 0x10000002), r(0x618), w(0x618, 0), r(0x724), w(0x724, 0), r(0x720), w(0x720, 0), r(0x71c), w(0x71c, 0),
              r(0x718), w(0x718, 0), r(0x710), w(0x710, 0x400),
              w(0xc40, 0), w(0x5420, 0), w(0x330, 0), w(0x338, 0), w(0x300, 0), w(0x1600, 0), w(0x618, 0), w(0x724, 0), w(0x720, 0), w(0x71c, 0),
              w(0x718, 0), w(0x710, 0)}));
  // RV770 to Sumo2: ROM_CNTL bit 1.
  CHECK(same(procedure(chip(Family::Juniper), {0xc40, 0x5420, 0x330, 0x338, 0x300, 0x1600}, nullptr, 0),
             {r(0xc40), w(0xc40, 0), r(0x5420), w(0x5420, 0), r(0x330), w(0x330, 0), r(0x338), w(0x338, 0), r(0x300), w(0x300, 0), r(0x1600), w(0x1600, 2),
              w(0xc40, 0), w(0x5420, 0), w(0x330, 0), w(0x338, 0), w(0x300, 0), w(0x1600, 0)}));
  // RV730: the SPLL bypass and its waits instead of setting ROM_CNTL bit 1.
  uint32_t timeouts = 9;
  CHECK(same(procedure(chip(Family::RV730), {0xc40, 0x5420, 0x330, 0x338, 0x300, 0x1600, 0x600}, &timeouts),
             {r(0xc40), w(0xc40, F & ~(1u << 21)), r(0x5420), w(0x5420, F & ~2u), r(0x330), w(0x330, F & ~0x101u), r(0x338), w(0x338, F & ~0x101u),
              r(0x300), w(0x300, F & ~0x30000u), r(0x1600), r(0x600), w(0x600, F), r(0x60c), w(0x1600, F & ~2u),
              w(0x600, F), r(0x60c), w(0xc40, F), w(0x5420, F), w(0x330, F), w(0x338, F), w(0x300, F), w(0x1600, F)}));
  CHECK(timeouts == 0);
  // Barts and later with and without display hardware.
  CHECK(same(procedure(chip(Family::Tahiti), {0x5420, 0x330, 0x338, 0x300, 0x1600}, nullptr, 0),
             {r(0x5420), w(0x5420, 0), r(0x330), w(0x330, 0), r(0x338), w(0x338, 0), r(0x300), w(0x300, 0), r(0x1600), w(0x1600, 2),
              w(0x5420, 0), w(0x330, 0), w(0x338, 0), w(0x300, 0), w(0x1600, 0)}));
  CHECK(same(procedure(chip(Family::Hainan), {0x5420, 0x1600}, nullptr, 0),
             {r(0x5420), w(0x5420, 0), r(0x1600), w(0x1600, 2), w(0x5420, 0), w(0x1600, 0)}));

  {  // The RV730 SPLL never reports the change: 100 ms each wait, the read goes on, everything restored.
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    AmdRadeonRegisterAccess access(mmio, chip(Family::RV730), time);
    FakeAmdRadeonBiosSources sources;
    sources.expansion_image = make_bios_image(true);
    mmio.poke(0x600, 0x1234);
    ByteBuffer out(host_allocator());
    uint32_t spll = 0;
    CHECK(AmdRadeonBios::read_disabled_rom(access, sources, out, &spll));
    CHECK(spll == 2);
    if (time.total_delay_us() != 2 * AmdRadeonBios::kSpllTimeoutUs) printf("  delay %llu now %llu\n", (unsigned long long)time.total_delay_us(), (unsigned long long)time.now_us());
    CHECK(time.total_delay_us() == 2 * AmdRadeonBios::kSpllTimeoutUs);
    CHECK(mmio.peek(0x600) == 0x1234);
  }
  {  // The ROM read fails: still everything restored, and nothing returned.
    RegisterModel mmio("mmio", 0x10000);
    FakeDriverTime time;
    AmdRadeonRegisterAccess access(mmio, chip(Family::RV670), time);
    FakeAmdRadeonBiosSources sources;
    mmio.poke(0x1600, 0xabcd0000);
    ByteBuffer out(host_allocator());
    CHECK(!AmdRadeonBios::read_disabled_rom(access, sources, out));
    CHECK(mmio.peek(0x1600) == 0xabcd0000 && out.size() == 0);
  }
}

void posted() {
  FakeDriverTime time;
  struct Case {
    Family family;
    uint32_t flags;
    uint32_t reg;   // the register that is made non-zero (0: none)
    uint32_t value;
    bool vm, apple, expected;
  };
  const Case cases[] = {
      {Family::R300, flag::kAgp, 0, 0, false, false, false},
      {Family::R300, flag::kAgp, 0x50, 0x02000000, false, false, true},
      {Family::R300, flag::kAgp, 0x3f8, 0x02000000, false, false, true},
      {Family::R300, flag::kAgp, 0x50, 0x01000000, false, false, false},
      {Family::R300, flag::kAgp, 0xf8, 0x4000000, false, false, true},
      {Family::R300, flag::kAgp, 0x50, 0x02000000, false, true, false},    // Apple EFI before R600
      {Family::RV515, flag::kPcie, 0x6080, 1, false, false, true},
      {Family::RV515, flag::kPcie, 0x6880, 1, false, false, true},
      {Family::RV515, flag::kPcie, 0x6880, 2, false, false, false},
      {Family::R600, flag::kPcie, 0x5428, 0x10000000, false, true, true},  // Apple EFI from R600 on: no exception
      {Family::R600, flag::kPcie, 0xf8, 1, false, false, false},
      {Family::Cedar, flag::kPcie, 0x6e70 + 0x9800, 1, false, false, true},
      {Family::Cedar, flag::kPcie, 0x6e70 + 0xb000, 1, false, false, false},   // Cedar has 4 CRTCs
      {Family::Cypress, flag::kPcie, 0x6e70 + 0xbc00, 1, false, false, true},
      {Family::Hainan, flag::kPcie, 0x6e70, 1, false, false, false},       // no display: CRTC test skipped
      {Family::Hainan, flag::kPcie, 0x5428, 1, false, false, true},
      {Family::Hawaii, flag::kPcie, 0x5428, 1, true, false, false},        // VM guest from Bonaire on
      {Family::Pitcairn, flag::kPcie, 0x5428, 1, true, false, true},
  };
  for (const Case& c : cases) {
    RegisterModel mmio("mmio", 0x20000);   // DCE4 CRTCs 2 to 5 lie above 64 KiB
    if (c.reg) mmio.poke(c.reg, c.value);
    AmdRadeonRegisterAccess access(mmio, chip(c.family, c.flags), time);
    const bool got = AmdRadeonBios::posted(access, c.vm, c.apple);
    if (got != c.expected) printf("  posted %s reg 0x%x\n", family_name(c.family), c.reg);
    CHECK(got == c.expected);
  }
}

void scratch() {
  FakeDriverTime time;
  RegisterModel mmio("mmio", 0x10000);
  AmdRadeonRegisterAccess r420(mmio, chip(Family::R420), time);
  CHECK(AmdRadeonBios::scratch_register(r420.chip(), 0) == 0x10 && AmdRadeonBios::scratch_register(r420.chip(), 7) == 0x2c);
  for (uint32_t i = 0; i < 8; ++i) mmio.poke(0x10 + 4 * i, 0x100 + i);
  uint32_t saved[AmdRadeonBios::kScratchCount] = {};
  AmdRadeonBios::save_scratch(r420, saved);
  CHECK(saved[0] == 0x100 && saved[7] == 0x107);
  for (uint32_t i = 0; i < 8; ++i) mmio.poke(0x10 + 4 * i, 0);
  AmdRadeonBios::restore_scratch(r420, saved);
  CHECK(mmio.peek(0x10) == 0x100 && mmio.peek(0x2c) == 0x107);
  RegisterModel mmio2("mmio2", 0x10000);
  AmdRadeonRegisterAccess r600(mmio2, chip(Family::R600), time);
  CHECK(AmdRadeonBios::scratch_register(r600.chip(), 0) == 0x1724 && AmdRadeonBios::scratch_register(r600.chip(), 7) == 0x1740);
}

}  // namespace

int main() {
  image_checks();
  vfct();
  source_order();
  disabled_rom();
  posted();
  scratch();
  if (g_failed) {
    printf("AmdRadeonBiosTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonBiosTest: all passed\n");
  return 0;
}
