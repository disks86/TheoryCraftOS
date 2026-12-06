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

// Host-side tests for the reparse point buffers (FSCTL_SET/DELETE_REPARSE_POINT) and the targets of links: good buffers as Windows' tests build them, every
// truncation and every bit flipped of them (refused or accepted, never read outside the buffer: the sanitizers watch that), and the names a link leads to.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "Process/ReparseData.hpp"

void bounds_violation(const char*, uint64_t, uint64_t) { abort(); }

using namespace process::windowsabi;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

struct HostAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return size ? aligned_alloc(alignment < 16 ? 16 : alignment, (size + 63) & ~uint64_t{63}) : nullptr; }
  void deallocate(void* p) override { free(p); }
};

static void put16(std::vector<uint8_t>* v, uint32_t x) { v->push_back(uint8_t(x)); v->push_back(uint8_t(x >> 8)); }
static void put32(std::vector<uint8_t>* v, uint32_t x) { put16(v, x & 0xFFFF); put16(v, x >> 16); }
static void put_name(std::vector<uint8_t>* v, const char* s) { for (; *s; ++s) put16(v, uint8_t(*s)); put16(v, 0); }

// What init_reparse_mount_point / init_reparse_symlink of Wine's ntdll test make: the substitute name at 0, "bogus" after it, both null-terminated.
static std::vector<uint8_t> link_buffer(uint32_t tag, const char* target, uint32_t flags) {
  const uint32_t target_bytes = uint32_t(strlen(target)) * 2;
  std::vector<uint8_t> v;
  put32(&v, tag);
  put16(&v, 0);      // ReparseDataLength (below)
  put16(&v, 0);
  put16(&v, 0);
  put16(&v, target_bytes);
  put16(&v, target_bytes + 2);
  put16(&v, 10);
  if (tag == kReparseTagSymlink) put32(&v, flags);
  put_name(&v, target);
  put_name(&v, "bogus");
  const uint32_t data_length = uint32_t(v.size() - 8);
  v[4] = uint8_t(data_length);
  v[5] = uint8_t(data_length >> 8);
  return v;
}

static std::vector<uint8_t> guid_buffer(uint32_t tag) {
  std::vector<uint8_t> v;
  put32(&v, tag);
  put16(&v, 5);
  put16(&v, 0);
  for (int i = 0; i < 16; ++i) v.push_back(0xCC);
  for (const char c : StringView("bogus")) v.push_back(uint8_t(c));
  return v;
}

static ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

static void test_set() {
  const std::vector<uint8_t> mount = link_buffer(kReparseTagMountPoint, "\\??\\C:\\dir\\", 0);
  CHECK(reparse_check_set(view(mount)) == 0);
  CHECK(reparse_tag_of(view(mount)) == kReparseTagMountPoint);
  const std::vector<uint8_t> symlink = link_buffer(kReparseTagSymlink, "target", kSymlinkFlagRelative);
  CHECK(reparse_check_set(view(symlink)) == 0);
  const std::vector<uint8_t> custom = guid_buffer(0xbeef);
  CHECK(reparse_check_set(view(custom)) == 0);
  CHECK(reparse_check_set(view(guid_buffer(0x1000beef))) == 0);
  CHECK(reparse_check_set(ConstByteView()) == kStatusInvalidBufferSize);
  // A buffer one byte longer or shorter than ReparseDataLength says.
  std::vector<uint8_t> longer = mount;
  longer.push_back(0);
  CHECK(reparse_check_set(view(longer)) == kStatusIoReparseDataInvalid);
  CHECK(reparse_check_set(view(mount).first(mount.size() - 1)) == kStatusIoReparseDataInvalid);
  // A mount point whose print name does not follow the substitute name, or that has something after it.
  std::vector<uint8_t> moved = mount;
  moved[12] += 2;
  CHECK(reparse_check_set(view(moved)) == kStatusIoReparseDataInvalid);
  // Tags that are not valid: the reserved ones, and bits outside IO_REPARSE_TAG_VALID_VALUES.
  for (const uint32_t tag : {0u, 1u, 2u, 0x00010000u, 0x0F000000u}) {
    std::vector<uint8_t> bad = guid_buffer(tag);
    CHECK(reparse_check_set(view(bad)) == kStatusIoReparseTagInvalid);
  }
  CHECK(reparse_tag_valid(3));
  // An empty symbolic link.
  CHECK(reparse_check_set(view(link_buffer(kReparseTagSymlink, "", kSymlinkFlagRelative))) == kStatusIoReparseDataInvalid);
  // A custom tag that is too short for its GUID header.
  CHECK(reparse_check_set(view(custom).first(20)) == kStatusIoReparseDataInvalid);
  // Every truncation and every bit flipped: an answer, and the sanitizers' silence.
  for (const std::vector<uint8_t>* good : {&mount, &symlink, &custom}) {
    for (size_t n = 0; n < good->size(); ++n) CHECK(reparse_check_set(view(*good).first(n)) != 0);
    for (size_t bit = 0; bit < good->size() * 8; ++bit) {
      std::vector<uint8_t> flipped = *good;
      flipped[bit / 8] ^= uint8_t(1u << (bit % 8));
      (void)reparse_check_set(view(flipped));
      ReparseLink link;
      if (reparse_parse_link(view(flipped), &link)) CHECK(link.substitute.size() % 2 == 0);
    }
  }
}

static void test_parse() {
  const std::vector<uint8_t> symlink = link_buffer(kReparseTagSymlink, "abc", kSymlinkFlagRelative);
  ReparseLink link;
  CHECK(reparse_parse_link(view(symlink), &link));
  CHECK(link.tag == kReparseTagSymlink && link.flags == kSymlinkFlagRelative);
  CHECK(link.substitute.size() == 6 && link.substitute[0] == 'a' && link.substitute[4] == 'c');
  CHECK(link.print.size() == 10 && link.print[0] == 'b');
  for (size_t n = 0; n < symlink.size(); ++n) {
    ReparseLink partial;
    if (reparse_parse_link(view(symlink).first(n), &partial)) CHECK(partial.substitute.size() + partial.print.size() <= n);
  }
  CHECK(!reparse_parse_link(view(guid_buffer(0xbeef)), &link));
  CHECK(reparse_same_guid(view(guid_buffer(0xbeef)), view(guid_buffer(0x1000beef))));
  std::vector<uint8_t> other = guid_buffer(0xbeef);
  other[10] = 0;
  CHECK(!reparse_same_guid(view(guid_buffer(0xbeef)), view(other)));
  CHECK(!reparse_same_guid(view(other).first(20), view(other)));
}

static void test_delete() {
  uint32_t tag = 0;
  std::vector<uint8_t> header = guid_buffer(0xbeef);
  header[4] = 0;
  CHECK(reparse_check_delete(view(header).first(24), &tag) == 0 && tag == 0xbeef);
  CHECK(reparse_check_delete(view(header).first(28), &tag) == kStatusIoReparseDataInvalid);
  CHECK(reparse_check_delete(view(header).first(8), &tag) == kStatusIoReparseDataInvalid);      // (only a tag of Microsoft's may come without its GUID)
  CHECK(reparse_check_delete(ConstByteView(), &tag) == kStatusInvalidBufferSize);
  CHECK(reparse_check_delete(view(header).first(1), &tag) == kStatusIoReparseDataInvalid);
  std::vector<uint8_t> mount = link_buffer(kReparseTagMountPoint, "\\??\\C:\\x", 0);
  CHECK(reparse_check_delete(view(mount), &tag) == kStatusIoReparseDataInvalid);
  mount[4] = mount[5] = 0;
  CHECK(reparse_check_delete(view(mount).first(8), &tag) == 0 && tag == kReparseTagMountPoint);
  CHECK(reparse_check_delete(view(mount).first(24), &tag) == 0);
  CHECK(reparse_check_delete(view(mount), &tag) == kStatusIoReparseDataInvalid);
  mount[0] = mount[1] = mount[2] = mount[3] = 0;
  CHECK(reparse_check_delete(view(mount).first(24), &tag) == kStatusIoReparseTagInvalid);
}

static void test_targets() {
  HostAllocator allocator;
  String out(allocator);
  bool trailing = false;
  CHECK(reparse_relative_target("/a/b", "c", &out, &trailing) == 0 && out == StringView("/a/b/c") && !trailing);
  CHECK(reparse_relative_target("/a/b", ".\\c\\..\\.\\c\\", &out, &trailing) == 0 && out == StringView("/a/b/c") && trailing);
  CHECK(reparse_relative_target("/a/b", "..", &out, &trailing) == 0 && out == StringView("/a"));
  CHECK(reparse_relative_target("/a", "..", &out, &trailing) == 0 && out == StringView("/"));
  CHECK(reparse_relative_target("/a", "..\\..", &out, &trailing) == kStatusIoReparseDataInvalid);
  CHECK(reparse_relative_target("/", "x\\y", &out, &trailing) == 0 && out == StringView("/x/y"));
  CHECK(reparse_relative_target("/a", "./c", &out, &trailing) == kStatusObjectNameInvalidReparse);
  CHECK(reparse_relative_target("/a", ".\\\\c", &out, &trailing) == kStatusObjectNameInvalidReparse);
  CHECK(reparse_relative_target("/a", "\\??\\C:\\x", &out, &trailing) == kStatusObjectNameInvalidReparse);
  CHECK(reparse_relative_target("/a", ".\\c.", &out, &trailing) == 0 && out == StringView("/a/c."));
  CHECK(reparse_check_absolute_names("a\\b\\") == 0);
  CHECK(reparse_check_absolute_names("a\\.\\b") == kStatusObjectPathNotFoundReparse);
  CHECK(reparse_check_absolute_names("a\\..\\b") == kStatusObjectNameInvalidReparse);
  CHECK(reparse_check_absolute_names("a\\\\b") == kStatusObjectNameInvalidReparse);
  CHECK(reparse_check_absolute_names("a|b") == kStatusObjectNameInvalidReparse);
  CHECK(reparse_check_absolute_names("") == 0);
}

int main() {
  test_set();
  test_parse();
  test_delete();
  test_targets();
  if (g_failed) {
    printf("ReparseDataTest: %d failed\n", g_failed);
    return 1;
  }
  printf("ReparseDataTest: all passed\n");
  return 0;
}
