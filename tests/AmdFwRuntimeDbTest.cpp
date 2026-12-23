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

// Host test of the PSP runtime database (docs/Hardware/AMD/FirmwarePspSmu.md section 8.12): location rules, header and directory, the boot
// configuration and SCPM entries, the training and SCPM decisions, and a parse of every truncated prefix and every single-bit flip.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwRuntimeDb.hpp"

using namespace hardware::amd_fw;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) {
  b[at] = static_cast<uint8_t>(v);
  b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

struct Entry {
  uint32_t type;
  uint16_t offset, size;
  std::vector<uint8_t> body;
};

// A database as the PSP lays it out: header, count, two bytes of alignment, the entries, then the bodies at their offsets.
std::vector<uint8_t> database(const std::vector<Entry>& entries, uint16_t cookie = kRuntimeDbCookie, uint16_t version = kRuntimeDbVersion,
                              size_t bytes = 0x400) {
  std::vector<uint8_t> b(bytes, 0);
  put16(b, 0, cookie);
  put16(b, 2, version);
  put16(b, 4, static_cast<uint16_t>(entries.size()));
  size_t at = kRuntimeDbEntriesOffset;
  for (const Entry& e : entries) {
    put32(b, at, e.type);
    put16(b, at + 4, e.offset);
    put16(b, at + 6, e.size);
    at += kRuntimeDbEntryBytes;
    for (size_t i = 0; i < e.body.size() && e.offset + i < b.size(); ++i) b[e.offset + i] = e.body[i];
  }
  return b;
}

std::vector<uint8_t> le32s(std::initializer_list<uint32_t> words) {
  std::vector<uint8_t> out;
  for (const uint32_t w : words) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(w >> (8 * i)));
  }
  return out;
}

ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }

void test_location() {
  uint64_t at = 0;
  const uint64_t vram = 16ull << 30;
  CHECK(runtime_db_location(ip(13, 0, 0), false, vram, 0, &at) && at == vram - 0x100000);
  CHECK(runtime_db_location(ip(11, 0, 7), false, vram, 0, &at) && at == vram - 0x100000);
  CHECK(runtime_db_location(ip(15, 0, 3), false, vram, 0x3F000000, &at) && at == 0x3F010000);
  CHECK(!runtime_db_location(ip(13, 0, 0), true, vram, 0, &at));     // APUs have none
  for (const uint8_t revision : {6, 12, 14, 15}) CHECK(!runtime_db_location(ip(13, 0, revision), false, vram, 0, &at));
  CHECK(!runtime_db_location(ip(13, 0, 0), false, 0x80000, 0, &at));   // smaller than the 1 MiB offset
  CHECK(!runtime_db_location(ip(15, 0, 3), false, vram, ~0ull - 0x100, &at));   // the sum wraps
  CHECK(!runtime_db_location(ip(15, 0, 3), false, vram, vram - 0x10000, &at));  // the 64 KiB area would leave VRAM
}

void test_parse() {
  const auto db = database({{1, 0x100, 4, le32s({0x1234})},
                            {6, 0x200, 4, le32s({2})},
                            {5, 0x300, 8, le32s({kBootCfgGecc | kBootCfgTwoStageDramTraining, 0})}});
  RuntimeDb parsed;
  CHECK(parse_runtime_db(view(db), &parsed) == RuntimeDbError::None);
  CHECK_EQ(parsed.entry_count, 3);
  CHECK(parsed.entries[2].type == 5 && parsed.entries[2].offset == 0x300 && parsed.entries[2].size == 8);
  uint32_t config = 0, scpm = 0;
  CHECK(runtime_db_boot_config(parsed, &config) == RuntimeDbError::None && config == 3);
  CHECK(runtime_db_scpm(parsed, &scpm) == RuntimeDbError::None && scpm == 2);
  ConstByteView body;
  CHECK(runtime_db_entry(parsed, PspRuntimeEntry::MgpuXgmi, 1, &body) == RuntimeDbError::NotFound);
  RuntimeDbDecision d = runtime_db_decide(view(db));
  CHECK(d.scpm_enabled && d.scpm_status == 2 && d.boot_config_valid && d.boot_config == 3 && d.memory_training);

  // Boot configuration without the two-stage bit: no training; SCPM 0: off.
  d = runtime_db_decide(view(database({{6, 0x40, 4, le32s({0})}, {5, 0x80, 8, le32s({kBootCfgGecc, 0})}})));
  CHECK(!d.scpm_enabled && d.boot_config_valid && d.boot_config == 1 && !d.memory_training);
  // No boot configuration entry, a bad cookie, a bad version, no database at all: training.
  d = runtime_db_decide(view(database({{6, 0x40, 4, le32s({1})}})));
  CHECK(d.scpm_enabled && d.scpm_status == 1 && !d.boot_config_valid && d.memory_training);
  CHECK(parse_runtime_db(view(database({}, 0x0ED4)), &parsed) == RuntimeDbError::NoDatabase);
  CHECK(runtime_db_decide(view(database({}, 0x0ED4))).memory_training);
  CHECK(parse_runtime_db(view(database({}, kRuntimeDbCookie, 0x0200)), &parsed) == RuntimeDbError::BadVersion);
  CHECK(runtime_db_decide(ConstByteView()).memory_training && !runtime_db_decide(ConstByteView()).scpm_enabled);

  // A boot configuration entry smaller than 8 bytes is invalid: the decision trains.
  auto small = database({{5, 0x80, 4, le32s({0})}});
  CHECK(parse_runtime_db(view(small), &parsed) == RuntimeDbError::None);
  CHECK(runtime_db_boot_config(parsed, &config) == RuntimeDbError::EntryTooSmall);
  CHECK(runtime_db_decide(view(small)).memory_training);
  // An entry past the end of what was read.
  auto far = database({{5, 0x3FC, 8, {}}});
  CHECK(parse_runtime_db(view(far), &parsed) == RuntimeDbError::None);
  CHECK(runtime_db_boot_config(parsed, &config) == RuntimeDbError::BadOffset);

  // 0x3F entries is the most; 0x40 is refused.
  std::vector<Entry> many(0x3F, Entry{1, 0x300, 4, {}});
  CHECK(parse_runtime_db(view(database(many)), &parsed) == RuntimeDbError::None && parsed.entry_count == 0x3F);
  many.push_back(Entry{1, 0x300, 4, {}});
  CHECK(parse_runtime_db(view(database(many)), &parsed) == RuntimeDbError::BadCount);
  // A directory that leaves the view.
  auto cut = database({{5, 0x80, 8, {}}, {6, 0x90, 4, {}}});
  cut.resize(kRuntimeDbEntriesOffset + kRuntimeDbEntryBytes + 3);
  CHECK(parse_runtime_db(view(cut), &parsed) == RuntimeDbError::Truncated);
  // A failed parse leaves the output alone.
  RuntimeDb untouched;
  untouched.entry_count = 7;
  CHECK(parse_runtime_db(view(cut), &untouched) == RuntimeDbError::Truncated && untouched.entry_count == 7);
}

// Every prefix and every single-bit flip: no sanitizer report, every body returned lies inside the input.
void test_truncation_and_flips() {
  const auto base = database({{6, 0x40, 4, le32s({1})}, {5, 0x48, 8, le32s({2, 0})}, {2, 0x60, 16, {}}}, kRuntimeDbCookie, kRuntimeDbVersion, 0x80);
  const auto check_one = [](const std::vector<uint8_t>& bytes) {
    RuntimeDb db;
    if (parse_runtime_db(view(bytes), &db) != RuntimeDbError::None) {
      (void)runtime_db_decide(view(bytes));
      return;
    }
    CHECK(db.entry_count < kRuntimeDbMaxEntries);
    for (const PspRuntimeEntry type : {PspRuntimeEntry::BootConfig, PspRuntimeEntry::PptableErrStatus, PspRuntimeEntry::MgpuCommon}) {
      ConstByteView body;
      if (runtime_db_entry(db, type, 4, &body) == RuntimeDbError::None) {
        CHECK(body.data() >= bytes.data() && body.data() + body.size() <= bytes.data() + bytes.size());
      }
    }
    (void)runtime_db_decide(view(bytes));
  };
  for (size_t n = 0; n <= base.size(); ++n) {
    std::vector<uint8_t> prefix(base.begin(), base.begin() + static_cast<long>(n));
    RuntimeDb db;
    const RuntimeDbError e = parse_runtime_db(view(prefix), &db);
    if (n < 4) CHECK(e == RuntimeDbError::NoDatabase);
    if (n >= 4 && n < kRuntimeDbEntriesOffset + 3 * kRuntimeDbEntryBytes) CHECK(e == RuntimeDbError::Truncated);
    check_one(prefix);
  }
  for (size_t bit = 0; bit < base.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = base;
    flipped[bit / 8] = static_cast<uint8_t>(flipped[bit / 8] ^ (1u << (bit % 8)));
    if (bit < 16) {
      RuntimeDb db;
      CHECK(parse_runtime_db(view(flipped), &db) != RuntimeDbError::None);   // the cookie
    }
    check_one(flipped);
  }
}

}  // namespace

int main() {
  test_location();
  test_parse();
  test_truncation_and_flips();
  if (g_failed) {
    printf("AmdFwRuntimeDbTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwRuntimeDbTest: all passed\n");
  return 0;
}
