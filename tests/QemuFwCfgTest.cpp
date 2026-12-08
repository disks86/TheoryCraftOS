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

// fw_cfg_match_entry against directory entries laid out as QEMU's docs/specs/fw_cfg.rst gives them: the entry scripts/qemu-run.py adds,
// other names (longer, shorter, a prefix), a name filling all 56 bytes with no NUL, and every truncation and bit flip under the sanitizers.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/Guest/QemuTestExit.hpp"

using namespace hardware;

static int failures = 0;
#define CHECK(c)                                                  \
  do {                                                            \
    if (!(c)) {                                                   \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
      ++failures;                                                 \
    }                                                             \
  } while (0)

static void make_entry(uint8_t (&entry)[kFwCfgDirectoryEntryBytes], uint32_t size, uint16_t select, const char* name) {
  memset(entry, 0, sizeof entry);
  entry[0] = uint8_t(size >> 24);
  entry[1] = uint8_t(size >> 16);
  entry[2] = uint8_t(size >> 8);
  entry[3] = uint8_t(size);
  entry[4] = uint8_t(select >> 8);
  entry[5] = uint8_t(select);
  entry[6] = 0xAB;      // (reserved: ignored)
  entry[7] = 0xCD;
  const size_t length = strlen(name);
  memcpy(entry + 8, name, length < kFwCfgNameBytes ? length : kFwCfgNameBytes);
}

int main() {
  uint8_t entry[kFwCfgDirectoryEntryBytes];
  const StringView wanted = QemuTestExit::kFwCfgName;

  // The file the runner adds: its key and size come back as given, big-endian.
  make_entry(entry, 1, 0x0025, "opt/org.theorycraftos/test-exit");
  Optional<FwCfgFile> file = fw_cfg_match_entry(ConstByteView(entry), wanted);
  CHECK(file.has_value());
  if (file) {
    CHECK(file->select == 0x0025);
    CHECK(file->size == 1);
  }
  make_entry(entry, 0x01020304, 0xBEEF, "opt/org.theorycraftos/test-exit");
  file = fw_cfg_match_entry(ConstByteView(entry), wanted);
  CHECK(file && file->size == 0x01020304 && file->select == 0xBEEF);

  // The display's file (hardware::QemuDisplay): found by its name, and only content starting with '1' says that blob scanouts are shown.
  make_entry(entry, 1, 0x0026, "opt/org.theorycraftos/blob-scanout");
  CHECK(fw_cfg_match_entry(ConstByteView(entry), QemuDisplay::kFwCfgName).has_value());
  CHECK(!fw_cfg_match_entry(ConstByteView(entry), wanted).has_value());
  const uint8_t yes[] = {'1'}, yes_newline[] = {'1', '\n'}, no[] = {'0'}, zero[] = {0}, flipped[] = {'1' ^ 0x01};
  CHECK(QemuDisplay::content_allows(ConstByteView(yes)));
  CHECK(QemuDisplay::content_allows(ConstByteView(yes_newline)));
  CHECK(!QemuDisplay::content_allows(ConstByteView(no)));
  CHECK(!QemuDisplay::content_allows(ConstByteView(zero)));
  CHECK(!QemuDisplay::content_allows(ConstByteView(flipped)));
  CHECK(!QemuDisplay::content_allows(ConstByteView()));      // (an empty file)
  CHECK(!QemuDisplay::shows_blob_scanouts());                 // (a host test has no fw_cfg device)

  // Other names: a prefix of the wanted one, one longer, one differing in its last byte, QEMU's own files.
  const char* others[] = {"opt/org.theorycraftos/test-exi", "opt/org.theorycraftos/test-exit2", "opt/org.theorycraftos/test-exiT",
                          "etc/boot-menu-wait", "bootorder", ""};
  for (const char* other : others) {
    make_entry(entry, 1, 0x20, other);
    CHECK(!fw_cfg_match_entry(ConstByteView(entry), wanted).has_value());
  }

  // A name filling all 56 bytes with no NUL is malformed, even when it starts with the wanted name.
  memset(entry, 'a', sizeof entry);
  CHECK(!fw_cfg_match_entry(ConstByteView(entry), StringView("aaaa")).has_value());
  // A 55-byte name (the longest a NUL still fits after) matches.
  char longest[kFwCfgNameBytes] = {};
  memset(longest, 'x', kFwCfgNameBytes - 1);
  make_entry(entry, 7, 0x30, longest);
  CHECK(fw_cfg_match_entry(ConstByteView(entry), StringView(longest, kFwCfgNameBytes - 1)).has_value());

  // Every truncation of a matching entry fails cleanly.
  make_entry(entry, 1, 0x0025, "opt/org.theorycraftos/test-exit");
  for (uint32_t length = 0; length < kFwCfgDirectoryEntryBytes; ++length)
    CHECK(!fw_cfg_match_entry(ConstByteView(entry).first(length), wanted).has_value());

  // Every single bit flip: a flip in the size, key or reserved bytes keeps the match (with the flipped value), a flip in the name or its
  // NUL never matches, and a flip after the NUL changes nothing.
  const uint32_t name_end = 8 + uint32_t(wanted.size());      // (the NUL)
  for (uint32_t byte = 0; byte < kFwCfgDirectoryEntryBytes; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      make_entry(entry, 1, 0x0025, "opt/org.theorycraftos/test-exit");
      entry[byte] ^= uint8_t(1u << bit);
      const Optional<FwCfgFile> got = fw_cfg_match_entry(ConstByteView(entry), wanted);
      if (byte < 8 || byte > name_end) CHECK(got.has_value());
      else CHECK(!got.has_value());
    }
  }

  if (failures) {
    printf("QemuFwCfgTest: %d failures\n", failures);
    return 1;
  }
  printf("QemuFwCfgTest: passed\n");
  return 0;
}
