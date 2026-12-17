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
// The Brotli decoder (src/Media/Brotli.hpp) against streams of the reference encoder (scripts/gen_brotli_test_data.py), cut off and damaged ones, and limits.
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "Media/Brotli.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static std::vector<uint8_t> read_file(const std::string& path) {
  std::vector<uint8_t> data;
  if (FILE* f = fopen(path.c_str(), "rb")) {
    uint8_t chunk[4096];
    for (size_t n; (n = fread(chunk, 1, sizeof chunk, f)) > 0;) data.insert(data.end(), chunk, chunk + n);
    fclose(f);
  } else {
    printf("FAILED: cannot read %s\n", path.c_str());
    ++g_failed;
  }
  return data;
}

static uint32_t crc32(ConstByteView data) {
  uint32_t crc = ~0u;
  for (const uint8_t b : data) {
    crc ^= b;
    for (int i = 0; i < 8; ++i) crc = crc >> 1 ^ ((0u - (crc & 1)) & 0xEDB88320u);
  }
  return ~crc;
}

int main(int argc, char** argv) {
  TestAllocator a;
  if (argc == 3) {   // BrotliTest file.br file: compares, for streams that are not in the repository
    const std::vector<uint8_t> in = read_file(argv[1]), expected = read_file(argv[2]);
    ByteBuffer out(a);
    CHECK(media::brotli_decompress(ConstByteView(in.data(), in.size()), &out, expected.size()));
    CHECK(out.view().equals(ConstByteView(expected.data(), expected.size())));
    return g_failed != 0;
  }
  const std::string folder = "tests/data/brotli/";
  FILE* index = fopen((folder + "index.txt").c_str(), "r");
  CHECK(index != nullptr);
  char name[64];
  unsigned long long size;
  unsigned crc;
  int streams = 0;
  while (index && fscanf(index, "%63s %llu %x", name, &size, &crc) == 3) {
    ++streams;
    const std::vector<uint8_t> in = read_file(folder + name + ".br");
    const ConstByteView data(in.data(), in.size());
    ByteBuffer out(a);
    CHECK(out.append(ConstByteView(reinterpret_cast<const uint8_t*>("before"), 6)));
    uint64_t used = 0;
    const bool ok = media::brotli_decompress(data, &out, size, &used);
    if (!ok || out.size() != size + 6 || crc32(out.view().dropped(6)) != crc || used != in.size()) {
      printf("FAILED: %s\n", name);
      ++g_failed;
      continue;
    }
    // One byte less than it needs: refused, and nothing is left behind.
    if (size != 0) {
      ByteBuffer small(a);
      CHECK(!media::brotli_decompress(data, &small, size - 1) && small.size() == 0);
    }
    // More after the end is not read.
    std::vector<uint8_t> longer = in;
    longer.insert(longer.end(), 5, 0xFF);
    ByteBuffer again(a);
    CHECK(media::brotli_decompress(ConstByteView(longer.data(), longer.size()), &again, size, &used) && used == in.size() && again.size() == size);
    // Cut off anywhere: refused.
    for (size_t cut = 0; cut < in.size(); cut += in.size() > 600 ? 1 + cut / 40 : 1) {
      const std::vector<uint8_t> part(in.begin(), in.begin() + static_cast<long>(cut));   // (its own memory: reading past it is caught)
      ByteBuffer none(a);
      CHECK(!media::brotli_decompress(ConstByteView(part.data(), part.size()), &none, size) && none.size() == 0);
    }
    // Damaged: whatever comes out, it stays within the limit and within memory.
    uint32_t seed = 12345;
    for (int round = 0; round < 400; ++round) {
      std::vector<uint8_t> bad = in;
      for (int flips = 0; flips < 1 + round % 4; ++flips) {
        seed = seed * 1664525 + 1013904223;
        const size_t span = round % 2 ? bad.size() : bad.size() < 200 ? bad.size() : 200;   // (the codes are at the front)
        bad[(seed >> 8) % span] ^= static_cast<uint8_t>(1u << (seed >> 28 & 7));
      }
      ByteBuffer some(a);
      (void)media::brotli_decompress(ConstByteView(bad.data(), bad.size()), &some, 200000);
      CHECK(some.size() <= 200000);
    }
  }
  if (index) fclose(index);
  CHECK(streams == 13);

  const auto refused = [&](std::initializer_list<uint8_t> bytes) {
    const std::vector<uint8_t> in(bytes);
    ByteBuffer out(a);
    return !media::brotli_decompress(ConstByteView(in.data(), in.size()), &out, 1 << 20);
  };
  CHECK(refused({}));
  CHECK(refused({0x11}));         // the large window extension
  CHECK(!refused({0x06}));        // a window of 16 bits, the last block, empty
  CHECK(refused({0x86}));         // ... with bits after it that are not zeros
  CHECK(refused({0x1C}));         // metadata with the reserved bit set
  CHECK(a.live == 0);
  if (g_failed == 0) printf("BrotliTest: all passed\n");
  return g_failed != 0;
}
