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

// Host-side tests for the checks of FILE_FULL_EA_INFORMATION lists (NtSetEaFile, NtCreateFile's EaBuffer): good lists, truncated ones, and every bit of a good
// list flipped, which must be refused or accepted without reading outside the list (the sanitizers watch that).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Process/EaList.hpp"

void bounds_violation(const char*, uint64_t, uint64_t) { abort(); }

using namespace process::windowsabi;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

// Appends one entry (NextEntryOffset filled in later by finish()).
static void add_entry(std::vector<uint8_t>* list, uint8_t flags, const char* name, const char* value) {
  while (list->size() % 4 != 0) list->push_back(0);
  const size_t name_size = strlen(name), value_size = strlen(value);
  const uint8_t header[8] = {0, 0, 0, 0, flags, uint8_t(name_size), uint8_t(value_size), uint8_t(value_size >> 8)};
  list->insert(list->end(), header, header + 8);
  list->insert(list->end(), name, name + name_size);
  list->push_back(0);
  list->insert(list->end(), value, value + value_size);
}

// Points every entry's NextEntryOffset at the next one (entries are found again by walking the sizes they say they have).
static void finish(std::vector<uint8_t>* list) {
  size_t at = 0;
  for (;;) {
    const size_t size = 8 + (*list)[at + 5] + 1 + ((*list)[at + 6] | ((*list)[at + 7] << 8));
    const size_t next = (size + 3) & ~size_t{3};
    if (at + next >= list->size()) break;
    (*list)[at] = uint8_t(next);
    (*list)[at + 1] = uint8_t(next >> 8);
    at += next;
  }
}

static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

int main() {
  uint32_t offset = 0xFFFFFFFFu;

  // The list of Wine's directory test: "foo" = "bar", passed with one byte of slack after the value.
  std::vector<uint8_t> one;
  add_entry(&one, 0, "foo", "bar");
  CHECK(ea_check_full_list(view(one), &offset) == kEaStatusSuccess);
  one.push_back(0);
  CHECK(ea_check_full_list(view(one), &offset) == kEaStatusSuccess);
  CHECK(ea_check_set_list(view(one), &offset) == kEaStatusSuccess && offset == 0);

  // Three entries, one of them with FILE_NEED_EA and one with an empty value (a removal).
  std::vector<uint8_t> three;
  add_entry(&three, 0, "ALPHA", "1");
  add_entry(&three, kEaFlagNeedEa, "beta.name", "a longer value");
  add_entry(&three, 0, "gamma", "");
  finish(&three);
  CHECK(ea_check_full_list(view(three), &offset) == kEaStatusSuccess);
  CHECK(ea_check_set_list(view(three), &offset) == kEaStatusSuccess);

  // An empty list: no entry at all for the I/O manager, nothing to change for a create.
  CHECK(ea_check_full_list(ConstByteView(), &offset) == kEaListInconsistent && offset == 0);
  CHECK(ea_check_set_list(ConstByteView(), &offset) == kEaStatusSuccess);

  // Every truncation of a good list is refused, at the entry that no longer fits.
  for (size_t n = 0; n < three.size(); ++n) {
    const uint32_t status = ea_check_full_list(ConstByteView(three.data(), n), &offset);
    CHECK(status == kEaListInconsistent);      // (no shorter prefix holds the whole chain)
    CHECK(offset <= n);
  }

  // A NextEntryOffset that is not where the entry ends, that is not 4-aligned, or that points past the end.
  std::vector<uint8_t> bad = three;
  bad[0] = uint8_t(bad[0] + 4);
  CHECK(ea_check_full_list(view(bad), &offset) == kEaListInconsistent && offset == 0);
  bad = three;
  bad[0] = uint8_t(bad[0] + 1);
  CHECK(ea_check_full_list(view(bad), &offset) == kEaListInconsistent && offset == 0);
  bad = three;
  const uint32_t second = three[0];
  bad[second] = 0xF0;
  bad[second + 1] = 0xFF;
  CHECK(ea_check_full_list(view(bad), &offset) == kEaListInconsistent && offset == second);

  // A name without its terminator.
  bad = one;
  bad[8 + 3] = 'x';
  CHECK(ea_check_full_list(view(bad), &offset) == kEaListInconsistent && offset == 0);

  // Names and flags NtSetEaFile refuses, with the offset of the entry.
  std::vector<uint8_t> names;
  add_entry(&names, 0, "good", "1");
  add_entry(&names, 0, "bad*name", "1");
  finish(&names);
  CHECK(ea_check_full_list(view(names), &offset) == kEaStatusSuccess);
  CHECK(ea_check_set_list(view(names), &offset) == kInvalidEaName && offset == names[0]);
  std::vector<uint8_t> empty_name;
  add_entry(&empty_name, 0, "", "1");
  CHECK(ea_check_set_list(view(empty_name), &offset) == kInvalidEaName && offset == 0);
  std::vector<uint8_t> control;
  add_entry(&control, 0, "a\tb", "1");
  CHECK(ea_check_set_list(view(control), &offset) == kInvalidEaName);
  std::vector<uint8_t> flag;
  add_entry(&flag, 0x01, "name", "1");
  CHECK(ea_check_set_list(view(flag), &offset) == kInvalidEaFlag && offset == 0);

  // Every single bit of a good list flipped: an answer, never a read outside the list.
  for (size_t byte = 0; byte < three.size(); ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = three;
      flipped[byte] ^= uint8_t(1u << bit);
      const uint32_t full = ea_check_full_list(view(flipped), &offset);
      CHECK(full == kEaStatusSuccess || full == kEaListInconsistent);
      CHECK(offset < flipped.size());
      const uint32_t set = ea_check_set_list(view(flipped), &offset);
      CHECK(set == kEaStatusSuccess || set == kEaListInconsistent || set == kInvalidEaName || set == kInvalidEaFlag);
      // ... and the same flipped list cut short.
      for (size_t n = 0; n <= flipped.size(); n += 3) {
        const uint32_t cut = ea_check_set_list(ConstByteView(flipped.data(), n), &offset);
        CHECK(cut == kEaStatusSuccess || cut == kEaListInconsistent || cut == kInvalidEaName || cut == kInvalidEaFlag);
      }
    }
  }

  // A chain whose offsets would wrap if they were added without care.
  std::vector<uint8_t> wrap = one;
  wrap[0] = 0xFC; wrap[1] = 0xFF; wrap[2] = 0xFF; wrap[3] = 0xFF;
  CHECK(ea_check_full_list(view(wrap), &offset) == kEaListInconsistent);

  if (g_failed) {
    printf("EaListTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("EaListTest: all checks passed\n");
  return 0;
}
