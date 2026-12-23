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

// Host test of the GFX6 / GFX7 firmware handling (docs/Hardware/AMD/SouthernSeaIslands.md sections 8.1 and 8.2): the file names and
// variants, the legacy sizes, the container parse of every image type, the legacy byte swap and jump tables, the one-set rule, the
// optional images, and every truncated prefix and single-bit flip of the parsed files (the views handed out must stay inside the file).
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"

using namespace hardware::amd_si;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;

void put32(Bytes& b, uint64_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(Bytes& b, uint64_t at, uint16_t v) {
  if (b.size() < at + 2) b.resize(at + 2);
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}

// A new-format file: the common header, `fields` after it at 32, the payload at 0x100 (words i * 0x01010101 + 1).
Bytes container(uint16_t major, const std::vector<uint32_t>& fields, uint32_t payload_words, uint32_t ucode_version = 0x55) {
  Bytes b(0x100, 0);
  put32(b, 4, 32 + 4 * static_cast<uint32_t>(fields.size()));
  put16(b, 8, major);
  put16(b, 10, 0);
  put16(b, 12, 6);
  put32(b, 16, ucode_version);
  put32(b, 20, payload_words * 4);
  put32(b, 24, 0x100);
  for (uint32_t i = 0; i < fields.size(); ++i) put32(b, 32 + 4 * i, fields[i]);
  for (uint32_t i = 0; i < payload_words; ++i) put32(b, 0x100 + 4 * i, i * 0x01010101u + 1);
  put32(b, 0, static_cast<uint32_t>(b.size()));
  return b;
}

Bytes legacy(uint32_t words) {
  Bytes b(uint64_t{words} * 4);
  for (uint32_t i = 0; i < words; ++i) {
    const uint32_t v = 0x10000000u + i;
    b[4 * i] = static_cast<uint8_t>(v >> 24);
    b[4 * i + 1] = static_cast<uint8_t>(v >> 16);
    b[4 * i + 2] = static_cast<uint8_t>(v >> 8);
    b[4 * i + 3] = static_cast<uint8_t>(v);
  }
  return b;
}

ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

std::string first_name(const FirmwareSelection& s, FirmwareSet set, FirmwareKind kind) {
  const FirmwareNames names = firmware_names(s, set, kind);
  return names.count ? std::string(names.names[0].c_str()) : std::string();
}

void test_names() {
  FirmwareSelection s;
  s.chip = Chip::Tahiti;
  CHECK(first_name(s, FirmwareSet::Amdgpu, FirmwareKind::Pfp) == "amdgpu/tahiti_pfp.bin");
  CHECK(first_name(s, FirmwareSet::Radeon, FirmwareKind::Rlc) == "radeon/tahiti_rlc.bin");
  CHECK(first_name(s, FirmwareSet::RadeonLegacy, FirmwareKind::Me) == "radeon/TAHITI_me.bin");
  CHECK(first_name(s, FirmwareSet::Amdgpu, FirmwareKind::Mec).empty());   // GFX6 has no MEC
  CHECK(first_name(s, FirmwareSet::Amdgpu, FirmwareKind::Sdma).empty());
  CHECK(first_name(s, FirmwareSet::Amdgpu, FirmwareKind::Mc) == "amdgpu/tahiti_mc.bin");
  s.mc_seq_misc0 = 0x58000000;
  CHECK(first_name(s, FirmwareSet::Amdgpu, FirmwareKind::Mc) == "amdgpu/si58_mc.bin");
  CHECK(uses_si58_mc(Chip::Tahiti, 0x58000000));
  CHECK(!uses_si58_mc(Chip::Bonaire, 0x58000000));   // GFX6 only
  // Legacy MC: mc2 then mc.
  const FirmwareNames legacy_mc = firmware_names(s, FirmwareSet::RadeonLegacy, FirmwareKind::Mc);
  CHECK_EQ(legacy_mc.count, 2);
  CHECK(std::string(legacy_mc.names[0].c_str()) == "radeon/TAHITI_mc2.bin");
  CHECK(std::string(legacy_mc.names[1].c_str()) == "radeon/TAHITI_mc.bin");
  s.chip = Chip::CapeVerde;
  s.mc_seq_misc0 = 0;
  CHECK(first_name(s, FirmwareSet::Amdgpu, FirmwareKind::Ce) == "amdgpu/verde_ce.bin");
  CHECK(first_name(s, FirmwareSet::RadeonLegacy, FirmwareKind::Ce) == "radeon/VERDE_ce.bin");
  // SMC variants of GFX6.
  struct SmcCase {
    Chip chip;
    uint16_t device;
    uint8_t revision;
    const char* stem;
  };
  const SmcCase cases[] = {
      {Chip::Tahiti, 0x6798, 0x81, "tahiti"},
      {Chip::Pitcairn, 0x6810, 0x81, "pitcairn_k"},
      {Chip::Pitcairn, 0x6811, 0x81, "pitcairn_k"},
      {Chip::Pitcairn, 0x6810, 0x00, "pitcairn"},
      {Chip::Pitcairn, 0x6818, 0x81, "pitcairn"},
      {Chip::CapeVerde, 0x6820, 0x81, "verde_k"},
      {Chip::CapeVerde, 0x6820, 0x83, "verde_k"},
      {Chip::CapeVerde, 0x6820, 0x87, "verde"},
      {Chip::CapeVerde, 0x6821, 0x87, "verde_k"},
      {Chip::CapeVerde, 0x6823, 0x87, "verde_k"},
      {Chip::CapeVerde, 0x682B, 0x87, "verde_k"},
      {Chip::CapeVerde, 0x682B, 0x81, "verde"},
      {Chip::Oland, 0x6604, 0x81, "oland_k"},
      {Chip::Oland, 0x6610, 0x83, "oland_k"},
      {Chip::Oland, 0x6604, 0x83, "oland"},
      {Chip::Hainan, 0x6660, 0x81, "hainan_k"},
      {Chip::Hainan, 0x6667, 0x83, "hainan_k"},
      {Chip::Hainan, 0x6665, 0xC3, "banks_k_2"},
      {Chip::Hainan, 0x6664, 0x83, "hainan"},
  };
  for (const SmcCase& c : cases) {
    FirmwareSelection sel;
    sel.chip = c.chip;
    sel.device = c.device;
    sel.revision = c.revision;
    CHECK(strcmp(smc_stem(sel, true), c.stem) == 0);
    CHECK(first_name(sel, FirmwareSet::Amdgpu, FirmwareKind::Smc) == std::string("amdgpu/") + c.stem + "_smc.bin");
  }
  // GFX7: the _k_ variants are radeon's only.
  FirmwareSelection b;
  b.chip = Chip::Bonaire;
  b.device = 0x6649;
  b.revision = 0x80;
  CHECK(first_name(b, FirmwareSet::Radeon, FirmwareKind::Smc) == "radeon/bonaire_k_smc.bin");
  CHECK(first_name(b, FirmwareSet::Amdgpu, FirmwareKind::Smc) == "amdgpu/bonaire_smc.bin");
  b.revision = 0;
  b.device = 0x665F;
  CHECK(first_name(b, FirmwareSet::Radeon, FirmwareKind::Smc) == "radeon/bonaire_k_smc.bin");
  b.device = 0x6649;
  CHECK(first_name(b, FirmwareSet::Radeon, FirmwareKind::Smc) == "radeon/bonaire_smc.bin");
  b.chip = Chip::Hawaii;
  b.revision = 0x80;
  CHECK(first_name(b, FirmwareSet::Radeon, FirmwareKind::Smc) == "radeon/hawaii_k_smc.bin");
  CHECK(first_name(b, FirmwareSet::RadeonLegacy, FirmwareKind::Smc) == "radeon/HAWAII_smc.bin");
  // GFX7 images.
  FirmwareSelection k;
  k.chip = Chip::Kaveri;
  CHECK(first_name(k, FirmwareSet::Amdgpu, FirmwareKind::Mec2) == "amdgpu/kaveri_mec2.bin");
  CHECK(first_name(k, FirmwareSet::RadeonLegacy, FirmwareKind::Mec2).empty());
  CHECK(first_name(k, FirmwareSet::Amdgpu, FirmwareKind::Sdma1) == "amdgpu/kaveri_sdma1.bin");
  CHECK(first_name(k, FirmwareSet::Radeon, FirmwareKind::Sdma1).empty());
  CHECK(first_name(k, FirmwareSet::Amdgpu, FirmwareKind::Mc).empty());    // APU
  CHECK(first_name(k, FirmwareSet::Amdgpu, FirmwareKind::Smc).empty());   // APU
  k.chip = Chip::Kabini;
  CHECK(first_name(k, FirmwareSet::Amdgpu, FirmwareKind::Mec2).empty());
  CHECK(first_name(k, FirmwareSet::Radeon, FirmwareKind::Sdma) == "radeon/kabini_sdma.bin");
  // Unknown chip: nothing.
  FirmwareSelection none;
  CHECK_EQ(firmware_names(none, FirmwareSet::Amdgpu, FirmwareKind::Pfp).count, 0);
  CHECK(strcmp(firmware_kind_name(FirmwareKind::Count), "unknown") == 0);
  CHECK(strcmp(firmware_set_name(FirmwareSet::RadeonLegacy), "radeon legacy") == 0);
}

void test_legacy_sizes() {
  CHECK_EQ(legacy_words(Chip::Tahiti, FirmwareKind::Pfp), 2144);
  CHECK_EQ(legacy_words(Chip::Tahiti, FirmwareKind::Mec), 0);
  CHECK_EQ(legacy_words(Chip::Bonaire, FirmwareKind::Mec), 4192);
  CHECK_EQ(legacy_words(Chip::Bonaire, FirmwareKind::Rlc), 2048);
  CHECK_EQ(legacy_words(Chip::Kaveri, FirmwareKind::Rlc), 2560);
  CHECK_EQ(legacy_words(Chip::Oland, FirmwareKind::Mc), 7769);
  CHECK_EQ(legacy_words(Chip::Bonaire, FirmwareKind::Mc), 7866);
  CHECK_EQ(legacy_words(Chip::Hawaii, FirmwareKind::Mc), 7933);
  CHECK_EQ(legacy_words(Chip::Kabini, FirmwareKind::Mc), 0);
  CHECK_EQ(legacy_words(Chip::Hawaii, FirmwareKind::Sdma), 1050);
  CHECK_EQ(legacy_mc2_words(Chip::Tahiti), 7808);
  CHECK_EQ(legacy_mc2_words(Chip::Pitcairn), 7775);
  CHECK_EQ(legacy_mc2_words(Chip::CapeVerde), 7875);
  CHECK_EQ(legacy_mc2_words(Chip::Hainan), 7863);
  CHECK_EQ(legacy_mc2_words(Chip::Hawaii), 8091);
  CHECK_EQ(legacy_mc2_words(Chip::Kaveri), 0);
  CHECK_EQ(legacy_smc_bytes(Chip::Tahiti), 0xF458);
  CHECK_EQ(legacy_smc_bytes(Chip::Hainan), 0xE67C);
  CHECK_EQ(legacy_smc_bytes(Chip::Hawaii), 0x1FDEC);
  CHECK_EQ(legacy_smc_bytes(Chip::Mullins), 0);
  CHECK_EQ(legacy_smc_start(Generation::Gfx6), 0x10000);
  CHECK_EQ(legacy_smc_start(Generation::Gfx7), 0x20000);
}

void test_parse_new() {
  amdsitest::TestAllocator allocator;
  AmdSiFirmwareImage image(allocator);
  // gfx v1: feature 3, jump table at word 4, 2 words.
  const Bytes pfp = container(1, {3, 4, 2}, 16);
  CHECK(image.parse(Chip::Bonaire, FirmwareKind::Pfp, FirmwareSet::Amdgpu, view(pfp)) == FirmwareError::None);
  CHECK(image.present());
  CHECK_EQ(image.word_count(), 16);
  CHECK_EQ(image.word(0), 1);
  CHECK_EQ(image.word(2), 2 * 0x01010101u + 1);
  CHECK_EQ(image.word(16), 0);   // past the end: 0, no read outside
  CHECK_EQ(image.ucode_version(), 0x55);
  CHECK_EQ(image.feature_version(), 3);
  CHECK_EQ(image.jump_table_offset(), 4);
  CHECK_EQ(image.jump_table_words(), 2);
  // A jump table outside the payload.
  CHECK(image.parse(Chip::Bonaire, FirmwareKind::Pfp, FirmwareSet::Amdgpu, view(container(1, {3, 15, 2}, 16))) == FirmwareError::BadOffset);
  CHECK(!image.present());
  // Wrong major.
  CHECK(image.parse(Chip::Bonaire, FirmwareKind::Me, FirmwareSet::Amdgpu, view(container(2, {3, 0, 0}, 16))) == FirmwareError::BadVersion);
  // RLC v1.
  const Bytes rlc = container(1, {7, 0x10, 0x20, 0, 0}, 8);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Rlc, FirmwareSet::Radeon, view(rlc)) == FirmwareError::None);
  CHECK_EQ(image.rlc_save_and_restore_offset(), 0x10);
  CHECK_EQ(image.rlc_clear_state_descriptor_offset(), 0x20);
  // SMC v1.
  const Bytes smc = container(1, {0x10000}, 8);
  CHECK(image.parse(Chip::Pitcairn, FirmwareKind::Smc, FirmwareSet::Amdgpu, view(smc)) == FirmwareError::None);
  CHECK_EQ(image.smc_start(), 0x10000);
  CHECK(image.parse(Chip::Pitcairn, FirmwareKind::Smc, FirmwareSet::Amdgpu, view(container(2, {0x10000, 0, 0}, 8))) == FirmwareError::BadVersion);
  // MC v1: an I/O table of 2 pairs inside the file (after the payload).
  Bytes mc = container(1, {16, 0}, 8);
  const uint32_t io_at = static_cast<uint32_t>(mc.size());
  put32(mc, io_at, 0x9F);
  put32(mc, io_at + 4, 0x1F0);
  put32(mc, io_at + 8, 0x05);
  put32(mc, io_at + 12, 0x23);
  put32(mc, 36, io_at);
  put32(mc, 0, static_cast<uint32_t>(mc.size()));
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Mc, FirmwareSet::Amdgpu, view(mc)) == FirmwareError::None);
  CHECK_EQ(image.mc_io_pairs(), 2);
  uint32_t index = 0, data = 0;
  image.mc_io_pair(1, &index, &data);
  CHECK_EQ(index, 5);
  CHECK_EQ(data, 0x23);
  image.mc_io_pair(2, &index, &data);   // out of range: zeros
  CHECK_EQ(index, 0);
  // An I/O size that is not whole pairs.
  Bytes mc_odd = mc;
  put32(mc_odd, 32, 12);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Mc, FirmwareSet::Amdgpu, view(mc_odd)) == FirmwareError::BadOffset);
  // SDMA v1.
  const Bytes sdma = container(1, {9, 1, 2, 3}, 8);
  CHECK(image.parse(Chip::Hawaii, FirmwareKind::Sdma, FirmwareSet::Amdgpu, view(sdma)) == FirmwareError::None);
  CHECK_EQ(image.feature_version(), 9);
  CHECK_EQ(image.jump_table_offset(), 2);
  CHECK_EQ(image.jump_table_words(), 3);
  // Size mismatch.
  Bytes grown = pfp;
  grown.push_back(0);
  CHECK(image.parse(Chip::Bonaire, FirmwareKind::Pfp, FirmwareSet::Amdgpu, view(grown)) == FirmwareError::SizeMismatch);
  // An image the chip does not have.
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Mec, FirmwareSet::Amdgpu, view(pfp)) == FirmwareError::NotApplicable);
  CHECK(image.parse(Chip::Kaveri, FirmwareKind::Smc, FirmwareSet::Amdgpu, view(smc)) == FirmwareError::NotApplicable);
}

void test_parse_legacy() {
  amdsitest::TestAllocator allocator;
  AmdSiFirmwareImage image(allocator);
  const Bytes me = legacy(2144);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Me, FirmwareSet::RadeonLegacy, view(me)) == FirmwareError::None);
  CHECK(image.legacy());
  CHECK_EQ(image.word(0), 0x10000000);   // byte-swapped
  CHECK_EQ(image.word(2143), 0x10000000 + 2143);
  CHECK_EQ(image.jump_table_words(), 0);   // GFX6 legacy CP files have none
  CHECK(image.parse(Chip::Bonaire, FirmwareKind::Me, FirmwareSet::RadeonLegacy, view(me)) == FirmwareError::None);
  CHECK_EQ(image.jump_table_offset(), 2048);
  CHECK_EQ(image.jump_table_words(), 96);
  CHECK(image.parse(Chip::Bonaire, FirmwareKind::Mec, FirmwareSet::RadeonLegacy, view(legacy(4192))) == FirmwareError::None);
  CHECK_EQ(image.jump_table_offset(), 4096);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Me, FirmwareSet::RadeonLegacy, view(legacy(2143))) == FirmwareError::BadLegacySize);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Mc, FirmwareSet::RadeonLegacy, view(legacy(7769))) == FirmwareError::None);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Mc, FirmwareSet::RadeonLegacy, view(legacy(7808))) == FirmwareError::None);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Mc, FirmwareSet::RadeonLegacy, view(legacy(7775))) == FirmwareError::BadLegacySize);
  CHECK_EQ(image.mc_io_pairs(), 0);
  Bytes smc(0xF458, 0xAB);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, view(smc)) == FirmwareError::None);
  CHECK_EQ(image.smc_start(), 0x10000);
  smc.push_back(0);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Smc, FirmwareSet::RadeonLegacy, view(smc)) == FirmwareError::BadLegacySize);
  Bytes odd(2144 * 4 + 2, 0);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Pfp, FirmwareSet::RadeonLegacy, view(odd)) == FirmwareError::BadLegacySize);
}

// Every prefix and every single-bit flip: either rejected, or accepted with every view inside the file and the jump table inside the payload.
void fuzz(Chip chip, FirmwareKind kind, FirmwareSet set, const Bytes& file) {
  amdsitest::TestAllocator allocator;
  AmdSiFirmwareImage image(allocator);
  uint32_t accepted_prefixes = 0;
  for (uint64_t n = 0; n < file.size(); ++n) {
    Bytes prefix(file.begin(), file.begin() + static_cast<long>(n));
    accepted_prefixes += image.parse(chip, kind, set, ConstByteView(prefix.data(), prefix.size())) == FirmwareError::None;
  }
  CHECK_EQ(accepted_prefixes, 0);
  Bytes flipped = file;
  for (uint64_t bit = 0; bit < flipped.size() * 8; ++bit) {
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    if (image.parse(chip, kind, set, view(flipped)) == FirmwareError::None) {
      CHECK(uint64_t{image.jump_table_offset()} + image.jump_table_words() <= image.word_count());
      for (uint32_t i = 0; i < image.word_count(); i += 97) (void)image.word(i);
      uint32_t a, b;
      for (uint32_t i = 0; i < image.mc_io_pairs(); ++i) image.mc_io_pair(i, &a, &b);
    }
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
  }
}

void test_fuzz() {
  fuzz(Chip::Bonaire, FirmwareKind::Pfp, FirmwareSet::Amdgpu, container(1, {3, 4, 2}, 16));
  fuzz(Chip::Tahiti, FirmwareKind::Rlc, FirmwareSet::Radeon, container(1, {7, 0x10, 0x20, 0, 0}, 8));
  fuzz(Chip::Pitcairn, FirmwareKind::Smc, FirmwareSet::Amdgpu, container(1, {0x10000}, 8));
  fuzz(Chip::Hawaii, FirmwareKind::Sdma, FirmwareSet::Amdgpu, container(1, {9, 1, 2, 3}, 8));
  Bytes mc = container(1, {8, 0}, 4);
  const uint32_t io_at = static_cast<uint32_t>(mc.size());
  put32(mc, io_at, 1);
  put32(mc, io_at + 4, 2);
  put32(mc, 36, io_at);
  put32(mc, 0, static_cast<uint32_t>(mc.size()));
  fuzz(Chip::Tahiti, FirmwareKind::Mc, FirmwareSet::Amdgpu, mc);
}

struct Files {
  std::vector<std::string> names;
  std::vector<Bytes> data;
  std::vector<MemoryFirmwareSource::Image> images;
  void add(const std::string& name, Bytes bytes) {
    names.push_back(name);
    data.push_back(std::move(bytes));
  }
  MemoryFirmwareSource source() {
    images.clear();
    for (uint64_t i = 0; i < names.size(); ++i) {
      images.push_back({StringView(names[i].c_str(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    }
    return MemoryFirmwareSource(ArrayView<const MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
};

void test_load() {
  amdsitest::TestAllocator allocator;
  // A Tahiti with amdgpu files and no SMC: loads, SMC missing is reported, set is amdgpu, IB opcode 0x3F.
  {
    Files f;
    for (const char* kind : {"pfp", "me", "ce"}) f.add(std::string("amdgpu/tahiti_") + kind + ".bin", container(1, {1, 0, 0}, 8));
    f.add("amdgpu/tahiti_rlc.bin", container(1, {1, 0, 0, 0, 0}, 8));
    f.add("amdgpu/tahiti_mc.bin", container(1, {0, 0}, 8));
    MemoryFirmwareSource source = f.source();
    AmdSiFirmware firmware(allocator);
    FirmwareSelection s;
    s.chip = Chip::Tahiti;
    const AmdSiFirmware::Result r = firmware.load(source, s, false);
    CHECK(r.error == FirmwareError::None);
    CHECK(r.smc_missing);
    CHECK(!r.mc_missing);
    CHECK(firmware.loaded());
    CHECK(firmware.set() == FirmwareSet::Amdgpu);
    CHECK(firmware.image(FirmwareKind::Mc).present());
    CHECK(!firmware.image(FirmwareKind::Smc).present());
    CHECK_EQ(firmware.indirect_buffer_opcode(Generation::Gfx6), 0x3F);
  }
  // Legacy radeon files with one new-format file mixed in: the set follows the PFP (legacy), and the mixed file fails its legacy size.
  {
    Files f;
    f.add("radeon/PITCAIRN_pfp.bin", legacy(2144));
    f.add("radeon/PITCAIRN_me.bin", legacy(2144));
    f.add("radeon/PITCAIRN_ce.bin", container(1, {1, 0, 0}, 8));
    f.add("radeon/pitcairn_ce.bin", container(1, {1, 0, 0}, 8));
    f.add("radeon/PITCAIRN_rlc.bin", legacy(2048));
    f.add("radeon/PITCAIRN_mc.bin", legacy(7769));
    MemoryFirmwareSource source = f.source();
    AmdSiFirmware firmware(allocator);
    FirmwareSelection s;
    s.chip = Chip::Pitcairn;
    const AmdSiFirmware::Result r = firmware.load(source, s, false);
    CHECK(r.error == FirmwareError::BadLegacySize);
    CHECK(r.failed == FirmwareKind::Ce);
    CHECK(!firmware.loaded());
    CHECK(!firmware.image(FirmwareKind::Pfp).present());   // nothing stays
  }
  // Complete legacy set: radeon's IB opcode 0x32 on GFX6.
  {
    Files f;
    for (const char* kind : {"pfp", "me", "ce"}) f.add(std::string("radeon/OLAND_") + kind + ".bin", legacy(2144));
    f.add("radeon/OLAND_rlc.bin", legacy(2048));
    f.add("radeon/OLAND_mc2.bin", legacy(7863));
    f.add("radeon/OLAND_smc.bin", Bytes(0xE7B4, 0));
    MemoryFirmwareSource source = f.source();
    AmdSiFirmware firmware(allocator);
    FirmwareSelection s;
    s.chip = Chip::Oland;
    const AmdSiFirmware::Result r = firmware.load(source, s, false);
    CHECK(r.error == FirmwareError::None);
    CHECK(!r.smc_missing);
    CHECK(firmware.set() == FirmwareSet::RadeonLegacy);
    CHECK_EQ(firmware.indirect_buffer_opcode(Generation::Gfx6), 0x32);
    CHECK_EQ(firmware.indirect_buffer_opcode(Generation::Gfx7), 0x3F);
  }
  // A discrete card without MC firmware: fatal unless the MC runs.
  {
    Files f;
    for (const char* kind : {"pfp", "me", "ce"}) f.add(std::string("radeon/hainan_") + kind + ".bin", container(1, {1, 0, 0}, 8));
    f.add("radeon/hainan_rlc.bin", container(1, {1, 0, 0, 0, 0}, 8));
    MemoryFirmwareSource source = f.source();
    AmdSiFirmware firmware(allocator);
    FirmwareSelection s;
    s.chip = Chip::Hainan;
    AmdSiFirmware::Result r = firmware.load(source, s, false);
    CHECK(r.error == FirmwareError::NotFound);
    CHECK(r.failed == FirmwareKind::Mc);
    CHECK(r.mc_missing);
    CHECK(std::string(r.name.c_str()) == "radeon/hainan_mc.bin");
    r = firmware.load(source, s, true);
    CHECK(r.error == FirmwareError::None);
    CHECK(r.mc_missing);
    CHECK(r.smc_missing);
    CHECK(firmware.set() == FirmwareSet::Radeon);
  }
  // Kaveri: mec2 and sdma1 fall back to mec and sdma; no MC or SMC asked for.
  {
    Files f;
    for (const char* kind : {"pfp", "me", "ce", "mec"}) f.add(std::string("amdgpu/kaveri_") + kind + ".bin", container(1, {1, 0, 0}, 8));
    f.add("amdgpu/kaveri_rlc.bin", container(1, {1, 0, 0, 0, 0}, 8));
    f.add("amdgpu/kaveri_sdma.bin", container(1, {1, 0, 0, 0}, 8));
    MemoryFirmwareSource source = f.source();
    AmdSiFirmware firmware(allocator);
    FirmwareSelection s;
    s.chip = Chip::Kaveri;
    const AmdSiFirmware::Result r = firmware.load(source, s, false);
    CHECK(r.error == FirmwareError::None);
    CHECK(!r.mc_missing);
    CHECK(!r.smc_missing);
    CHECK(&firmware.image(FirmwareKind::Mec2) == &firmware.image(FirmwareKind::Mec));
    CHECK(&firmware.image(FirmwareKind::Sdma1) == &firmware.image(FirmwareKind::Sdma));
    CHECK(firmware.image(FirmwareKind::Mec2).present());
  }
  // No files at all; a broken PFP is reported over a missing one.
  {
    Files f;
    MemoryFirmwareSource source = f.source();
    AmdSiFirmware firmware(allocator);
    FirmwareSelection s;
    s.chip = Chip::Bonaire;
    AmdSiFirmware::Result r = firmware.load(source, s, false);
    CHECK(r.error == FirmwareError::NotFound);
    CHECK(r.failed == FirmwareKind::Pfp);
    CHECK(std::string(r.name.c_str()) == "amdgpu/bonaire_pfp.bin");
    Files g;
    g.add("radeon/bonaire_pfp.bin", container(3, {1, 0, 0}, 8));
    MemoryFirmwareSource broken = g.source();
    r = firmware.load(broken, s, false);
    CHECK(r.error == FirmwareError::BadVersion);
    FirmwareSelection unknown;
    CHECK(firmware.load(broken, unknown, false).error == FirmwareError::NotApplicable);
  }
  CHECK(strcmp(firmware_error_name(FirmwareError::BadLegacySize), "bad legacy size") == 0);
}

}  // namespace

int main() {
  test_names();
  test_legacy_sizes();
  test_parse_new();
  test_parse_legacy();
  test_fuzz();
  test_load();
  if (g_failed) {
    printf("AmdSiFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiFirmwareTest: all passed\n");
  return 0;
}
