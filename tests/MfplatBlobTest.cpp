// TheoryCraftOS - a minimal UEFI x86_64 operating system.
// Copyright (C) 2026 Christopher Schaefer
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// Host test of mfplat.dll's readers of serialized data (src/Windows/mfplat/blob.inc, freestanding C for Windows): the attribute blob that
// MFInitAttributesFromBlob and MFDeserializeAttributesFromStream read, and the cursor MFDeserializePresentationDescriptor reads with. A blob with one item
// of every kind is read back; then every truncation and every single-bit change of it is read from a block of exactly its size, and every byte the reader
// says an item has is touched, so that a bound the reader gets wrong is an AddressSanitizer report. (The functions over these readers, with their COM
// objects, run under QEMU: tests/windows/mfplattest.c.)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef size_t SIZE_T;
typedef int BOOL;
struct GUID { uint32_t Data1; uint16_t Data2, Data3; uint8_t Data4[8]; };
#define _Static_assert static_assert
#include "../src/Windows/mfplat/blob.inc"

static int g_failed, g_checks;
static void check(bool ok, const char *what) {
  ++g_checks;
  if (!ok) { ++g_failed; printf("FAILED: %s\n", what); }
}

// A blob as MFGetAttributesAsBlob lays it out: the entries after the header, the data from the end backwards.
struct Writer {
  std::vector<BlobEntry> entries;
  std::vector<std::vector<UINT8>> data;
  void add(UINT32 key, UINT64 type, const void *bytes, size_t size) {
    BlobEntry e;
    memset(&e, 0, sizeof e);
    e.key.Data1 = key;
    e.type = type;
    entries.push_back(e);
    data.emplace_back(static_cast<const UINT8 *>(bytes), static_cast<const UINT8 *>(bytes) + size);
  }
  void add_u32(UINT32 key, UINT32 v) { add(key, BLOB_KIND_UINT32, nullptr, 0); entries.back().u.u32 = v; }
  void add_u64(UINT32 key, UINT64 v) { add(key, BLOB_KIND_UINT64, nullptr, 0); entries.back().u.u64 = v; }
  void add_double(UINT32 key, double v) { add(key, BLOB_KIND_DOUBLE, nullptr, 0); entries.back().u.number = v; }
  void add_unknown(UINT32 key) { add(key, BLOB_KIND_IUNKNOWN, nullptr, 0); }
  std::vector<UINT8> build() {
    size_t total = sizeof(BlobHeader) + entries.size() * sizeof(BlobEntry);
    for (auto &d : data) total += d.size();
    std::vector<UINT8> blob(total);
    BlobHeader header = {BLOB_MAGIC, static_cast<UINT32>(entries.size())};
    memcpy(blob.data(), &header, sizeof header);
    size_t at = total;
    for (size_t i = 0; i < entries.size(); ++i) {
      BlobEntry e = entries[i];
      if (e.type == BLOB_KIND_GUID || e.type == BLOB_KIND_STRING || e.type == BLOB_KIND_BLOB) {
        at -= data[i].size();
        if (!data[i].empty()) memcpy(blob.data() + at, data[i].data(), data[i].size());
        e.u.data.size = data[i].size();
        e.u.data.offset = at;
      }
      memcpy(blob.data() + sizeof header + i * sizeof e, &e, sizeof e);
    }
    return blob;
  }
};

// Reads a blob from a block of exactly its size and touches everything the reader gives out. Returns the number of items read, or -1 for a refusal.
static volatile unsigned g_sink;
static int read_all(const UINT8 *bytes, size_t size, std::vector<BlobItem> *items_out = nullptr) {
  UINT8 *exact = static_cast<UINT8 *>(malloc(size ? size : 1));
  if (size) memcpy(exact, bytes, size);
  UINT32 count = 0;
  int result = -1;
  if (blob_parse_header(exact, size, &count) == BLOB_OK) {
    result = static_cast<int>(count);
    for (UINT32 i = 0; i < count; ++i) {
      BlobItem item;
      if (blob_parse_entry(exact, size, i, &item) != BLOB_OK) { result = -1; break; }
      unsigned sum = 0;
      for (size_t b = 0; b < item.bytes; ++b) sum += item.data[b];
      g_sink = g_sink + sum;
      if (item.bytes && (item.data < exact || item.data + item.bytes > exact + size)) check(false, "an item's data lies outside the blob");
      if (item.kind == BLOB_KIND_STRING && (item.bytes < 2 || item.bytes % 2 || item.data[item.bytes - 1] || item.data[item.bytes - 2]))
        check(false, "a string without its terminator was accepted");
      if (item.kind == BLOB_KIND_GUID && item.bytes != sizeof(GUID)) check(false, "a GUID of another size was accepted");
      if (items_out) {
        // (the data pointer is into `exact`, which is freed below: point into the caller's bytes instead)
        BlobItem copy = item;
        copy.data = item.data ? bytes + (item.data - exact) : nullptr;
        items_out->push_back(copy);
      }
    }
  }
  free(exact);
  return result;
}

static void test_blob() {
  static const UINT8 guid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  static const UINT8 text[] = {'t', 0, 'e', 0, 'x', 0, 't', 0, 0, 0};
  static const UINT8 bytes[] = {0xde, 0xad, 0xbe, 0xef, 0x01};
  Writer w;
  w.add_u32(1, 0x12345678);
  w.add_u64(2, 0x123456789abcdef0ull);
  w.add_double(3, 2.5);
  w.add(4, BLOB_KIND_GUID, guid, sizeof guid);
  w.add(5, BLOB_KIND_STRING, text, sizeof text);
  w.add(6, BLOB_KIND_BLOB, bytes, sizeof bytes);
  w.add_unknown(7);
  w.add(8, BLOB_KIND_BLOB, nullptr, 0);
  const std::vector<UINT8> blob = w.build();

  std::vector<BlobItem> items;
  check(read_all(blob.data(), blob.size(), &items) == 8 && items.size() == 8, "a blob with an item of every kind is read");
  if (items.size() == 8) {
    check(items[0].key.Data1 == 1 && items[0].kind == BLOB_KIND_UINT32 && items[0].u.u32 == 0x12345678, "the UINT32");
    check(items[1].kind == BLOB_KIND_UINT64 && items[1].u.u64 == 0x123456789abcdef0ull, "the UINT64");
    check(items[2].kind == BLOB_KIND_DOUBLE && items[2].u.number == 2.5, "the double");
    check(items[3].kind == BLOB_KIND_GUID && items[3].bytes == 16 && !memcmp(items[3].data, guid, 16), "the GUID");
    check(items[4].kind == BLOB_KIND_STRING && items[4].bytes == sizeof text && !memcmp(items[4].data, text, sizeof text), "the string");
    check(items[5].kind == BLOB_KIND_BLOB && items[5].bytes == sizeof bytes && !memcmp(items[5].data, bytes, sizeof bytes), "the byte array");
    check(items[6].kind == BLOB_KIND_IUNKNOWN && items[6].bytes == 0 && !items[6].data, "the object has an entry and no data");
    check(items[7].kind == BLOB_KIND_BLOB && items[7].bytes == 0, "the empty byte array");
  }

  // Every truncation is refused: the blob's last bytes are the first data item's, so any cut takes something an entry points at.
  int accepted = 0;
  for (size_t size = 0; size < blob.size(); ++size)
    if (read_all(blob.data(), size) >= 0) ++accepted;
  check(accepted == 0, "every truncation of the blob is refused");

  // Every single-bit change: whatever it decides, nothing outside the blob is read (read_all touches every byte it is given).
  std::vector<UINT8> damaged = blob;
  int refused = 0;
  for (size_t bit = 0; bit < blob.size() * 8; ++bit) {
    damaged[bit / 8] ^= static_cast<UINT8>(1u << (bit % 8));
    if (read_all(damaged.data(), damaged.size()) < 0) ++refused;
    damaged[bit / 8] ^= static_cast<UINT8>(1u << (bit % 8));
  }
  check(refused > 0, "some single-bit changes are refused");
  // ... and two bits at a time in the header and the entries, where the count, the kinds, the sizes and the offsets are.
  const size_t head_bits = (sizeof(BlobHeader) + w.entries.size() * sizeof(BlobEntry)) * 8;
  for (size_t a = 0; a < head_bits; ++a) {
    for (size_t b = a + 1; b < head_bits; b += 13) {
      damaged[a / 8] ^= static_cast<UINT8>(1u << (a % 8));
      damaged[b / 8] ^= static_cast<UINT8>(1u << (b % 8));
      read_all(damaged.data(), damaged.size());
      damaged[a / 8] ^= static_cast<UINT8>(1u << (a % 8));
      damaged[b / 8] ^= static_cast<UINT8>(1u << (b % 8));
    }
  }

  // Particular lies.
  UINT32 count;
  BlobItem item;
  check(blob_parse_header(blob.data(), 7, &count) == BLOB_INVALID, "a blob shorter than its header is invalid");
  std::vector<UINT8> wrong = blob;
  wrong[0] ^= 1;
  check(blob_parse_header(wrong.data(), wrong.size(), &count) == BLOB_UNEXPECTED, "another signature is not an attribute blob");
  wrong = blob;
  const UINT32 huge = 0xffffffffu;
  memcpy(wrong.data() + 4, &huge, 4);
  check(blob_parse_header(wrong.data(), wrong.size(), &count) == BLOB_INVALID, "a count the blob has no room for is invalid");
  // (the string's entry is the fifth: its size is at 24 and its offset at 32 of the entry)
  const size_t string_entry = sizeof(BlobHeader) + 4 * sizeof(BlobEntry);
  wrong = blob;
  const UINT64 past = 0xffffffffffffffffull;
  memcpy(wrong.data() + string_entry + 32, &past, 8);
  check(blob_parse_entry(wrong.data(), wrong.size(), 4, &item) == BLOB_INVALID, "an offset past the end is invalid");
  wrong = blob;
  memcpy(wrong.data() + string_entry + 24, &past, 8);
  check(blob_parse_entry(wrong.data(), wrong.size(), 4, &item) == BLOB_INVALID, "a size that wraps with its offset is invalid");
  wrong = blob;
  const UINT64 odd = sizeof text - 1;
  memcpy(wrong.data() + string_entry + 24, &odd, 8);
  check(blob_parse_entry(wrong.data(), wrong.size(), 4, &item) == BLOB_UNEXPECTED, "a string of half a character is refused");
  wrong = blob;
  const UINT64 unterminated = sizeof text - 2;
  memcpy(wrong.data() + string_entry + 24, &unterminated, 8);
  check(blob_parse_entry(wrong.data(), wrong.size(), 4, &item) == BLOB_UNEXPECTED, "a string without a terminator is refused");
  wrong = blob;
  const UINT64 no_kind = 0x100000013ull;      // (the UINT32's number with a bit above the low 32 set)
  memcpy(wrong.data() + sizeof(BlobHeader) + 16, &no_kind, 8);
  check(blob_parse_entry(wrong.data(), wrong.size(), 0, &item) == BLOB_UNEXPECTED, "a kind that is no kind is refused");
  const size_t guid_entry = sizeof(BlobHeader) + 3 * sizeof(BlobEntry);
  wrong = blob;
  const UINT64 short_guid = 15;
  memcpy(wrong.data() + guid_entry + 24, &short_guid, 8);
  check(blob_parse_entry(wrong.data(), wrong.size(), 3, &item) == BLOB_UNEXPECTED, "a GUID of 15 bytes is refused");

  // The empty blob.
  Writer none;
  const std::vector<UINT8> empty = none.build();
  check(empty.size() == sizeof(BlobHeader) && read_all(empty.data(), empty.size()) == 0, "a blob of no items is read");
}

static void test_cursor() {
  UINT8 bytes[10];
  for (int i = 0; i < 10; ++i) bytes[i] = static_cast<UINT8>(i + 1);
  UINT8 *exact = static_cast<UINT8 *>(malloc(sizeof bytes));
  memcpy(exact, bytes, sizeof bytes);
  ByteCursor c = {exact, sizeof bytes, 0};
  UINT32 number = 0;
  const UINT8 *view = nullptr;
  check(cursor_read_u32(&c, &number) && number == 0x04030201u && c.at == 4, "the cursor reads a number");
  check(cursor_take(&c, 4, &view) && view == exact + 4 && c.at == 8, "the cursor gives bytes in place");
  check(!cursor_read_u32(&c, &number) && c.at == 8, "a read past the end fails and does not move the cursor");
  check(!cursor_take(&c, 3, &view) && !cursor_take(&c, static_cast<SIZE_T>(-1), &view), "a view past the end fails, however large");
  UINT8 two[2];
  check(cursor_read(&c, two, 2) && two[0] == 9 && two[1] == 10 && c.at == c.size, "the cursor reads to the end");
  check(!cursor_read(&c, two, 1) && cursor_take(&c, 0, &view), "at the end only nothing can be read");
  free(exact);
  // Every length of input, every request size: never a read outside.
  bool exact_reads = true;
  for (size_t size = 0; size <= sizeof bytes; ++size) {
    UINT8 *block = static_cast<UINT8 *>(malloc(size ? size : 1));
    if (size) memcpy(block, bytes, size);
    for (size_t want = 0; want <= sizeof bytes + 2; ++want) {
      ByteCursor k = {block, size, 0};
      UINT8 out[16];
      const bool ok = cursor_read(&k, out, want);
      if (ok != (want <= size)) exact_reads = false;
    }
    free(block);
  }
  check(exact_reads, "the cursor reads exactly what is there, for every input length");
}

int main() {
  test_blob();
  test_cursor();
  printf("MfplatBlobTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
