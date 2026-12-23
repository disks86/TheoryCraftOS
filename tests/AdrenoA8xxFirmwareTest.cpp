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

// The firmware files and the preemption-record sizes (AdrenoA8xx.md section 8 "Files" and section 10 "Where the sizes come from"): the names of
// every chip against the document's table, reading through a firmware source (missing, damaged and optional files), and the record sizes from
// SQE context-record tables built here as section 10 describes them (version 1 and 2 tables, the A810 and A845 disagreements), with every
// truncated prefix and every single-bit flip of an image.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxFirmware.hpp"

using namespace hardware::adreno_a8xx;
using hardware::driver::MemoryFirmwareSource;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const ChipInfo& chip_of(Chip which) {
  for (const ChipInfo& chip : chip_catalog())
    if (chip.chip == which) return chip;
  return chip_catalog()[0];
}

bool same(StringView a, const char* b) { return b ? a.equals(StringView(b)) : a.empty(); }

void test_names() {
  struct Row {
    Chip chip;
    const char *sqe, *gmu, *aqe, *zap;
  };
  // Section 8 "Files".
  const Row rows[] = {
      {Chip::A830, "gen80000_sqe.fw", "gen80000_gmu.bin", "gen80000_aqe.fw", nullptr},
      {Chip::X2, "gen80100_sqe.fw", "gen80100_gmu.bin", "gen80100_aqe.fw", nullptr},
      {Chip::X285, "gen80100_sqe.fw", "gen80100_gmu.bin", "gen80100_aqe.fw", nullptr},
      {Chip::A840, "gen80200_sqe.fw", "gen80200_gmu.bin", "gen80200_aqe.fw", nullptr},
      {Chip::A810, "gen80300_sqe.fw", "gen80300_gmu.bin", nullptr, "gen80300_zap.mbn"},
      {Chip::A845, "gen81100_sqe.fw", "gen81400_gmu.bin", "gen81100_aqe.fw", nullptr},
      {Chip::A850, "gen81100_sqe.fw", "gen81100_gmu.bin", "gen81100_aqe.fw", nullptr},
  };
  for (const Row& row : rows) {
    const FirmwareNames names = firmware_names(chip_of(row.chip));
    CHECK(same(names.sqe, row.sqe));
    CHECK(same(names.gmu, row.gmu));
    CHECK(same(names.aqe, row.aqe));
    CHECK(same(names.zap, row.zap));
  }
}

std::vector<uint8_t> words_to_bytes(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> bytes(words.size() * 4);
  for (size_t i = 0; i < words.size(); ++i)
    for (int b = 0; b < 4; ++b) bytes[i * 4 + b] = static_cast<uint8_t>(words[i] >> (8 * b));
  return bytes;
}

struct Entry {
  uint32_t minor, record_kib, aqe_kib;
};
// An SQE file with a context-record table (section 10): file dword 0 is the header, loaded dword 5 the magic, dword 6 the table's offset.
std::vector<uint8_t> sqe_with_table(uint32_t version_major, uint32_t version_minor, const std::vector<Entry>& entries, bool magic = true) {
  std::vector<uint32_t> w;
  w.push_back(0x1234);   // header (not loaded)
  for (int i = 0; i < 5; ++i) w.push_back(0x70000000u + i);
  w.push_back(magic ? 0x550ADDEDu : 0x0012345u);   // loaded dword 5 (bits 31:24 are not part of the magic)
  w.push_back(0x05000008);                      // loaded dword 6: the table at loaded dword 8 (bits 31:24 ignored)
  w.push_back(0);                               // loaded dword 7
  w.push_back(version_major << 12 | version_minor);
  w.push_back(static_cast<uint32_t>(entries.size()) << 16 | 3);
  w.push_back(0);
  w.push_back(0);
  for (const Entry& e : entries) {
    w.push_back(8u << 28 | e.minor << 16 | 0x0001);
    w.push_back(e.record_kib);
    w.push_back(e.aqe_kib);
  }
  w.push_back(0xdeadbeef);
  return words_to_bytes(w);
}

// The entries of gen80200_sqe.fw-like images (section 10: version 2, sizes before GMEM).
const std::vector<Entry> kVersion2 = {{0, 1248, 16}, {4, 1248, 16}, {2, 1276, 16}, {5, 1276, 16}, {9, 1276, 16}, {11, 1276, 16},
                                      {1, 1584, 16}, {10, 1584, 16}, {6, 940, 16}, {3, 462, 0}, {8, 462, 0}};

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

void test_record_sizes_version2() {
  const std::vector<uint8_t> image = sqe_with_table(0, 2, kVersion2);
  // With GMEM added the table equals the fixed sizes of section 10 for A830, X2, A840, A850 and x285.
  for (const Chip chip : {Chip::A830, Chip::X2, Chip::A840, Chip::A850, Chip::X285}) {
    const RecordSizes sizes = record_sizes(chip_of(chip), view(image));
    CHECK(sizes.table == hardware::adreno_cs::PreemptTableStatus::Found);
    CHECK(sizes.table_bytes == sizes.fixed_bytes);
    CHECK(!sizes.table_differs);
    CHECK(sizes.record_bytes == sizes.fixed_bytes);
    CHECK(sizes.aqe_bytes == 16 * 1024);
  }
  CHECK(record_sizes(chip_of(Chip::A830), view(image)).record_bytes == 13536ull * 1024);
  CHECK(record_sizes(chip_of(Chip::X2), view(image)).record_bytes == 23088ull * 1024);
  CHECK(record_sizes(chip_of(Chip::X285), view(image)).record_bytes == 17712ull * 1024);
  // A810: 462 + 576 = 1038 KiB against the fixed 4558 KiB. The larger is allocated; the disagreement is reported. No AQE.
  const RecordSizes a810 = record_sizes(chip_of(Chip::A810), view(image));
  CHECK(a810.table == hardware::adreno_cs::PreemptTableStatus::Found);
  CHECK(a810.table_bytes == page_round_up(1038ull * 1024) && a810.table_differs);   // rounded up to a page: 1040 KiB
  CHECK(a810.record_bytes == page_round_up(4558ull * 1024) && a810.fixed_bytes == 4560ull * 1024);
  CHECK(a810.aqe_bytes == 0 && a810.table_aqe_bytes == 0);
  // A845: no 8.14 entry in any table: the fixed 13564 KiB and KGSL's 16 KiB AQE record.
  const RecordSizes a845 = record_sizes(chip_of(Chip::A845), view(image));
  CHECK(a845.table == hardware::adreno_cs::PreemptTableStatus::NoEntry);
  CHECK(a845.record_bytes == 13564ull * 1024 && a845.aqe_bytes == 16 * 1024 && !a845.table_differs);
}

void test_record_sizes_other_tables() {
  // gen80000_sqe.fw: a version 1 table whose sizes include GMEM.
  const std::vector<uint8_t> v1 = sqe_with_table(0, 1, {{0, 13536, 16}});
  RecordSizes a830 = record_sizes(chip_of(Chip::A830), view(v1));
  CHECK(a830.table == hardware::adreno_cs::PreemptTableStatus::Found && a830.table_bytes == 13536ull * 1024 && !a830.table_differs);
  // A table that asks for more than the fixed size wins, rounded up to a page; its AQE size too.
  const std::vector<uint8_t> big = sqe_with_table(0, 2, {{0, 2001, 33}});
  a830 = record_sizes(chip_of(Chip::A830), view(big));
  CHECK(a830.table_bytes == page_round_up((2001ull + 12288) * 1024) && a830.table_differs);
  CHECK(a830.record_bytes == a830.table_bytes && a830.aqe_bytes == 36 * 1024);
  // No magic (as gen70900_sqe.fw): the fixed sizes.
  const std::vector<uint8_t> none = sqe_with_table(0, 2, kVersion2, false);
  a830 = record_sizes(chip_of(Chip::A830), view(none));
  CHECK(a830.table == hardware::adreno_cs::PreemptTableStatus::NoTable && a830.record_bytes == 13536ull * 1024 && a830.aqe_bytes == 16 * 1024);
  // Not an image at all.
  const uint8_t odd[3] = {1, 2, 3};
  a830 = record_sizes(chip_of(Chip::A830), ConstByteView(odd, 3));
  CHECK(a830.record_bytes == 13536ull * 1024 && a830.table == hardware::adreno_cs::PreemptTableStatus::NoTable);
}

// Every truncated prefix and every single-bit flip: never below the fixed size, always page multiples, never a crash (ASan watches the reads).
void test_record_sizes_damaged() {
  const std::vector<uint8_t> image = sqe_with_table(0, 2, kVersion2);
  for (const Chip chip : {Chip::A830, Chip::A810, Chip::X2}) {
    const ChipInfo& info = chip_of(chip);
    for (size_t length = 0; length <= image.size(); ++length) {
      std::vector<uint8_t> prefix(image.begin(), image.begin() + static_cast<long>(length));
      const RecordSizes sizes = record_sizes(info, ConstByteView(prefix.data(), prefix.size()));
      CHECK(sizes.record_bytes >= sizes.fixed_bytes && sizes.record_bytes % 4096 == 0 && sizes.aqe_bytes % 4096 == 0);
    }
    uint32_t found = 0;
    for (size_t bit = 0; bit < image.size() * 8; ++bit) {
      std::vector<uint8_t> flipped = image;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      const RecordSizes sizes = record_sizes(info, view(flipped));
      CHECK(sizes.record_bytes >= sizes.fixed_bytes && sizes.record_bytes % 4096 == 0 && sizes.aqe_bytes % 4096 == 0);
      CHECK(has_aqe(info) || sizes.aqe_bytes == 0);
      found += sizes.table == hardware::adreno_cs::PreemptTableStatus::Found;
    }
    CHECK(found > 0);
  }
}

void test_read_files() {
  drivertest::DmaArena arena;
  const std::vector<uint8_t> sqe = sqe_with_table(0, 2, kVersion2);
  const uint8_t gmu[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  const uint8_t aqe[8] = {0xaa, 0, 0, 0, 0xbb, 0, 0, 0};
  const uint8_t bad[6] = {1, 2, 3, 4, 5, 6};
  const ChipInfo& a830 = chip_of(Chip::A830);

  {   // Everything there, under the linux-firmware names.
    const MemoryFirmwareSource::Image images[] = {{"qcom/gen80000_sqe.fw", view(sqe)}, {"qcom/gen80000_gmu.bin", ConstByteView(gmu, 16)},
                                                  {"qcom/gen80000_aqe.fw", ConstByteView(aqe, 8)}};
    MemoryFirmwareSource source(images);
    FirmwareFiles files(arena);
    CHECK(read_firmware_files(&source, a830, &files) == FirmwareStatus::Ok);
    CHECK(files.has_aqe && files.sqe.size() == sqe.size() && files.gmu.size() == 16 && files.aqe.size() == 8);
    CHECK(files.missing.empty());
  }
  {   // No AQE file: an ordinary outcome. Plain names (without "qcom/") are found too.
    const MemoryFirmwareSource::Image images[] = {{"gen80000_sqe.fw", view(sqe)}, {"gen80000_gmu.bin", ConstByteView(gmu, 16)}};
    MemoryFirmwareSource source(images);
    FirmwareFiles files(arena);
    CHECK(read_firmware_files(&source, a830, &files) == FirmwareStatus::Ok);
    CHECK(!files.has_aqe && files.aqe.size() == 0);
  }
  {   // The A810 never reads an AQE file, even if one with an A8xx name is present.
    const MemoryFirmwareSource::Image images[] = {{"qcom/gen80300_sqe.fw", view(sqe)}, {"qcom/gen80300_gmu.bin", ConstByteView(gmu, 16)},
                                                  {"qcom/gen80000_aqe.fw", ConstByteView(aqe, 8)}};
    MemoryFirmwareSource source(images);
    FirmwareFiles files(arena);
    CHECK(read_firmware_files(&source, chip_of(Chip::A810), &files) == FirmwareStatus::Ok);
    CHECK(!files.has_aqe);
  }
  {   // Missing SQE, missing GMU: named for status().
    const MemoryFirmwareSource::Image images[] = {{"qcom/gen80000_gmu.bin", ConstByteView(gmu, 16)}};
    MemoryFirmwareSource source(images);
    FirmwareFiles files(arena);
    CHECK(read_firmware_files(&source, a830, &files) == FirmwareStatus::NoSqe);
    CHECK(files.missing.equals(StringView("gen80000_sqe.fw")));
    const MemoryFirmwareSource::Image only_sqe[] = {{"qcom/gen80000_sqe.fw", view(sqe)}};
    MemoryFirmwareSource source2(only_sqe);
    CHECK(read_firmware_files(&source2, a830, &files) == FirmwareStatus::NoGmu);
    CHECK(files.missing.equals(StringView("gen80000_gmu.bin")));
  }
  {   // Damaged images: an SQE that is not dwords or holds only the header, an AQE that is not dwords.
    const uint8_t header_only[4] = {1, 0, 0, 0};
    const MemoryFirmwareSource::Image odd_sqe[] = {{"qcom/gen80000_sqe.fw", ConstByteView(bad, 6)}, {"qcom/gen80000_gmu.bin", ConstByteView(gmu, 16)}};
    MemoryFirmwareSource s1(odd_sqe);
    FirmwareFiles files(arena);
    CHECK(read_firmware_files(&s1, a830, &files) == FirmwareStatus::BadSqe);
    const MemoryFirmwareSource::Image short_sqe[] = {{"qcom/gen80000_sqe.fw", ConstByteView(header_only, 4)},
                                                     {"qcom/gen80000_gmu.bin", ConstByteView(gmu, 16)}};
    MemoryFirmwareSource s2(short_sqe);
    CHECK(read_firmware_files(&s2, a830, &files) == FirmwareStatus::BadSqe);
    const MemoryFirmwareSource::Image odd_aqe[] = {{"qcom/gen80000_sqe.fw", view(sqe)}, {"qcom/gen80000_gmu.bin", ConstByteView(gmu, 16)},
                                                   {"qcom/gen80000_aqe.fw", ConstByteView(bad, 6)}};
    MemoryFirmwareSource s3(odd_aqe);
    CHECK(read_firmware_files(&s3, a830, &files) == FirmwareStatus::BadAqe);
  }
  {   // No source at all (an image without a file system).
    FirmwareFiles files(arena);
    CHECK(read_firmware_files(nullptr, a830, &files) == FirmwareStatus::NoSource);
    CHECK(files.missing.equals(StringView("gen80000_sqe.fw")));
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(FirmwareStatus::OutOfMemory); ++s) CHECK(strcmp(firmware_status_name(static_cast<FirmwareStatus>(s)), "?") != 0);
  CHECK(arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  test_names();
  test_record_sizes_version2();
  test_record_sizes_other_tables();
  test_record_sizes_damaged();
  test_read_files();
  if (g_failed) {
    printf("AdrenoA8xxFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxFirmwareTest: all passed\n");
  return 0;
}
