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

// The RDP bulk decompressor (Rdp/RdpBulk.hpp): the RDP 6.0 tables checked as a Huffman code, the RDP 6.0 example of the Open Specifications
// walkthrough, then streams of packets (random bytes, text, bitmap-like rows, long runs, sizes that force PACKET_AT_FRONT and the flushes of
// data that would grow) from the reference compressors of tests/RdpBulkReference.hpp through the decompressor, for each of RDP 4.0, 5.0, 6.0
// and 6.1 (with and without the level-2 compressor); then every packet cut short and with bits flipped: the decompressor must fail or give
// some output, never read or write out of bounds.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "RdpBulkReference.hpp"
#include "Network/RemoteDesktop/Rdp/RdpBulk.hpp"

using namespace network::remote::rdp;
using bulkref::Bytes;

namespace {

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    return aligned_alloc(alignment < 16 ? 16 : alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override {
    if (p) {
      --live;
      free(p);
    }
  }
};

int g_failed = 0;
#define CHECK(...)                                            \
  do {                                                        \
    if (!(__VA_ARGS__)) {                                     \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); \
      ++g_failed;                                             \
    }                                                         \
  } while (0)

uint64_t g_rng = 0x9E3779B97F4A7C15ull;
uint32_t rnd() {
  g_rng ^= g_rng << 13, g_rng ^= g_rng >> 7, g_rng ^= g_rng << 17;
  return uint32_t(g_rng >> 11);
}

// Data of the kinds a server compresses.
Bytes make_data(uint32_t kind, uint32_t size) {
  Bytes v(size);
  switch (kind % 5) {
    case 0:   // random
      for (auto& c : v) c = uint8_t(rnd());
      break;
    case 1: {   // text
      static const char* kWords[] = {"the ", "bell ", "tolls ", "for ", "thee ", "Remote ", "Desktop ", "window ", "\r\n", "0x1F, "};
      size_t at = 0;
      while (at < size) {
        const char* w = kWords[rnd() % 10];
        for (size_t i = 0; w[i] && at < size; ++i) v[at++] = uint8_t(w[i]);
      }
      break;
    }
    case 2: {   // 32-bit pixel rows with a little noise, each like the one above
      const uint32_t row = 64 * 4;
      for (uint32_t i = 0; i < size; ++i) v[i] = i < row ? uint8_t(i * 7) : uint8_t(v[i - row] + (rnd() % 23 == 0 ? 1 : 0));
      break;
    }
    case 3:   // long runs
      for (uint32_t i = 0; i < size; ++i) v[i] = uint8_t((i / 3000) * 17);
      break;
    default: {   // drawing orders: short records, often repeated
      for (uint32_t i = 0; i < size; ++i) v[i] = uint8_t((i % 13) < 5 ? 0x19 : (rnd() % 4) * 0x11);
      break;
    }
  }
  return v;
}

bool same(ConstByteView a, const Bytes& b) { return a.size() == b.size() && (b.empty() || memcmp(a.data(), b.data(), b.size()) == 0); }

// The RDP 6.0 code tables: prefix-free, and complete (Kraft's sum is one), as canonical Huffman codes are.
void test_tables() {
  auto check = [](const uint8_t* lengths, const uint16_t* codes, uint32_t count) {
    double kraft = 0;
    bool prefix_free = true;
    for (uint32_t i = 0; i < count; ++i) {
      kraft += 1.0 / double(1u << lengths[i]);
      for (uint32_t j = 0; j < count; ++j) {
        if (i == j || lengths[j] < lengths[i]) continue;
        // (least significant bit first: code i is a prefix of code j if they agree in i's low bits)
        if ((codes[j] & ((1u << lengths[i]) - 1)) == codes[i]) prefix_free = false;
      }
    }
    return prefix_free && kraft > 0.999999 && kraft < 1.000001;
  };
  CHECK(check(bulk::kLecLengths, bulk::kLecCodes, 294));
  CHECK(check(bulk::kLomLengths, bulk::kLomCodes, 32));
}

// "RDP 6.0 Bulk Decompression Walkthrough" (Microsoft Open Specifications blog): 16 bytes that decode, step by step, to the 16 of the example.
// The blog takes the bits of each byte most significant first; the codes it reads that way (68 bits: literals, copy offsets, a cached offset,
// lengths) are the codes in the order they are sent. Windows and FreeRDP pack them into bytes least significant bit first (which is why the
// code tables hold bit-reversed canonical codes, as in Deflate), and so does this decompressor: the same 68 bits are packed that way here,
// with the EOS code after them (the blog's example stops before it).
void test_walkthrough() {
  TestAllocator a;
  {
    BulkDecompressor d(a);
    const uint8_t blog[] = {0x24, 0x89, 0xd1, 0x2e, 0x79, 0x64, 0x32, 0x60, 0xc8, 0x7d, 0xfd, 0x6d, 0x01, 0x60, 0x32, 0xee};
    const Bytes want = {0x01, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x0a, 0x00, 0x20, 0x00, 0x20, 0x00, 0x80, 0x00, 0x80, 0x00};
    bulkref::LsbWriter w;
    for (uint32_t bit = 0; bit < 68; ++bit) w.put((blog[bit / 8] >> (7 - bit % 8)) & 1, 1);
    w.put(bulk::kLecCodes[256], bulk::kLecLengths[256]);
    const Bytes in = w.finish();
    ConstByteView out;
    CHECK(d.decompress(bulk::kTypeRdp6 | bulk::kCompressed | bulk::kFlushed, ConstByteView(in.data(), in.size()), &out) == BulkDecompressor::Status::Ok);
    CHECK(same(out, want));
  }
  CHECK(a.live == 0);
}

// MS-RDPBCGR 3.1.8.4.1's RDP 4.0 example: "for.whom.the.bell.tolls,.the.bell.tolls.for.thee!" compressed by hand from the encoding rules
// (literals and the copy-tuples the specification lists), then decompressed.
void test_rdp4_example() {
  TestAllocator a;
  const std::string text = "for.whom.the.bell.tolls,.the.bell.tolls.for.thee!";
  bulkref::MsbWriter w;
  auto lit = [&](char c) { w.put(uint8_t(c), 8); };   // (all below 0x80)
  for (char c : std::string("for.whom.the.bell.tolls,")) lit(c);
  // ".the.bell.tolls" from 16 back (length 15: 110 + 3 bits, 8 + 7), '.', "for." from 40 back (length 4: 10 + 2 bits), "the" from 35 back
  // (length 3: 0), then "e!".
  w.put(0xF, 4), w.put(16, 6), w.put(0x6, 3), w.put(7, 3);
  lit('.');
  w.put(0xF, 4), w.put(40, 6), w.put(0x2, 2), w.put(0, 2);
  w.put(0xF, 4), w.put(35, 6), w.put(0, 1);
  lit('e'), lit('!');
  const Bytes in = w.finish();
  BulkDecompressor d(a);
  ConstByteView out;
  CHECK(d.decompress(bulk::kType8K | bulk::kCompressed | bulk::kFlushed, ConstByteView(in.data(), in.size()), &out) == BulkDecompressor::Status::Ok);
  CHECK(same(out, Bytes(text.begin(), text.end())));
  CHECK(in.size() < text.size());
}

template <class Compressor>
void round_trip(const char* name, Compressor& c, uint32_t packets, uint32_t max_size, std::vector<bulkref::Packet>* keep) {
  TestAllocator a;
  int compressed = 0, at_front = 0, flushed = 0, bad = 0;
  uint64_t in_total = 0, out_total = 0;
  {
    BulkDecompressor d(a);
    for (uint32_t i = 0; i < packets; ++i) {
      const uint32_t size = i % 7 == 0 ? rnd() % 64 : rnd() % max_size;
      const Bytes data = make_data(rnd(), size);
      const bulkref::Packet p = c.compress(data);
      compressed += (p.flags & bulk::kCompressed) != 0;
      at_front += (p.flags & bulk::kAtFront) != 0;
      flushed += (p.flags & bulk::kFlushed) != 0;
      in_total += size;
      out_total += p.data.size();
      ConstByteView out;
      const BulkDecompressor::Status s = d.decompress(p.flags, ConstByteView(p.data.data(), p.data.size()), &out);
      if (s != BulkDecompressor::Status::Ok || !same(out, data)) {
        if (bad++ < 3) printf("  %s: packet %u (flags %02x, %u bytes) %s\n", name, i, p.flags, size, s == BulkDecompressor::Status::Ok ? "differs" : "failed");
      }
      if (keep && keep->size() < 40) keep->push_back(p);
    }
  }
  printf("  %s: %u packets, %d compressed, %d at front, %d flushed, %llu -> %llu bytes\n", name, packets, compressed, at_front, flushed,
         (unsigned long long)in_total, (unsigned long long)out_total);
  CHECK(bad == 0);
  CHECK(compressed > int(packets) / 4);
  CHECK(a.live == 0);
}

// Damage: the packets of a stream, one at a time cut short or with a bit flipped, the rest after it as they were.
void damage(const char* name, const std::vector<bulkref::Packet>& stream) {
  TestAllocator a;
  int failures = 0, runs = 0;
  for (size_t k = 0; k < stream.size(); ++k)
    for (uint32_t trial = 0; trial < 8; ++trial) {
      BulkDecompressor d(a);
      for (size_t i = 0; i < stream.size() && i <= k + 2; ++i) {
        Bytes data = stream[i].data;
        uint8_t flags = stream[i].flags;
        if (i == k) {
          if (trial < 4) data.resize(data.size() * trial / 4);
          else if (!data.empty()) data[rnd() % data.size()] ^= uint8_t(1u << (rnd() % 8));
          if (trial == 7) flags ^= uint8_t(1u << (5 + rnd() % 3));
        }
        ConstByteView out;
        failures += d.decompress(flags, ConstByteView(data.data(), data.size()), &out) != BulkDecompressor::Status::Ok;
        if (out.size()) {   // (whatever came out is readable)
          volatile uint8_t sum = 0;
          for (uint8_t c : out) sum = uint8_t(sum + c);
        }
      }
      ++runs;
    }
  printf("  %s: %d damaged runs, %d packets refused\n", name, runs, failures);
  CHECK(failures > 0);
  CHECK(a.live == 0);
}

void test_round_trips() {
  {
    bulkref::Mppc c(false);
    std::vector<bulkref::Packet> stream;
    round_trip("RDP 4.0", c, 400, 6000, &stream);
    damage("RDP 4.0", stream);
  }
  {
    bulkref::Mppc c(true);
    std::vector<bulkref::Packet> stream;
    round_trip("RDP 5.0", c, 400, 20000, &stream);
    damage("RDP 5.0", stream);
  }
  {
    bulkref::Mppc c(true);
    c.allow_wrap = false;
    round_trip("RDP 5.0 (no wrapping)", c, 100, 16000, nullptr);
  }
  {
    bulkref::Ncrush c;
    std::vector<bulkref::Packet> stream;
    round_trip("RDP 6.0", c, 400, 20000, &stream);
    damage("RDP 6.0", stream);
  }
  {
    bulkref::Ncrush c;
    c.use_cache = false;
    round_trip("RDP 6.0 (no offset cache)", c, 100, 16000, nullptr);
  }
  {
    bulkref::Xcrush c;
    c.choice = 0;
    round_trip("RDP 6.1", c, 200, 30000, nullptr);
  }
  {
    bulkref::Xcrush c;
    c.choice = 0xA5A5A5A5u;
    std::vector<bulkref::Packet> stream;
    round_trip("RDP 6.1 with level 2", c, 400, 30000, &stream);
    damage("RDP 6.1", stream);
  }
}

// Data that is not compressed passes through (and PACKET_FLUSHED empties the history even then); unknown types fail.
void test_flags() {
  TestAllocator a;
  {
    BulkDecompressor d(a);
    const uint8_t raw[] = {1, 2, 3};
    ConstByteView out;
    for (uint8_t type = 0; type < 4; ++type) {
      CHECK(d.decompress(uint8_t(type | bulk::kFlushed), ConstByteView(raw, 3), &out) == BulkDecompressor::Status::Ok);
      CHECK(out.data() == raw && out.size() == 3);
    }
    CHECK(d.decompress(0x04 | bulk::kCompressed, ConstByteView(raw, 3), &out) == BulkDecompressor::Status::Corrupt);
    CHECK(d.decompress(0x0F, ConstByteView(raw, 3), &out) == BulkDecompressor::Status::Corrupt);
    // An RDP 6.0 stream without its EOS, and a copy before the start of the history.
    bulkref::LsbWriter w;
    w.put(bulk::kLecCodes['a'], bulk::kLecLengths['a']);
    Bytes no_eos = w.finish();
    CHECK(d.decompress(bulk::kTypeRdp6 | bulk::kCompressed | bulk::kFlushed, ConstByteView(no_eos.data(), no_eos.size()), &out) == BulkDecompressor::Status::Corrupt);
    bulkref::LsbWriter w2;
    w2.put(bulk::kLecCodes[257 + 4], bulk::kLecLengths[257 + 4]), w2.put(1, 1);   // offset 5
    w2.put(bulk::kLomCodes[0], bulk::kLomLengths[0]);
    w2.put(bulk::kLecCodes[256], bulk::kLecLengths[256]);
    Bytes early = w2.finish();
    CHECK(d.decompress(bulk::kTypeRdp6 | bulk::kCompressed | bulk::kFlushed, ConstByteView(early.data(), early.size()), &out) == BulkDecompressor::Status::Corrupt);
    // RDP 6.1 matches outside the history.
    const uint8_t bad61[] = {bulk::kL1Compressed, 0, 1, 0, 0x10, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF};
    CHECK(d.decompress(bulk::kTypeRdp61 | bulk::kCompressed, ConstByteView(bad61, sizeof bad61), &out) == BulkDecompressor::Status::Corrupt);
  }
  CHECK(a.live == 0);
}

}  // namespace

int main() {
  printf("tables\n");
  test_tables();
  printf("walkthrough\n");
  test_walkthrough();
  printf("RDP 4.0 example\n");
  test_rdp4_example();
  printf("flags\n");
  test_flags();
  printf("round trips\n");
  test_round_trips();
  if (g_failed) {
    printf("RdpBulkTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpBulkTest: all passed\n");
  return 0;
}
