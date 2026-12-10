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

// MPPC (RFC 2118): the RFC's bit encodings worked by hand, round trips across many packets (the history wrapping to the front,
// flushes, data that does not compress), and corrupt, truncated and bit-flipped packets.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "Media/Mppc.hpp"

using namespace media::mppc;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

// The bits written out as text ("1111 000011 ..."; spaces ignored), padded with zeros to the byte: independent of the codec's writer.
static Bytes bits(const std::string& text) {
  Bytes out;
  int n = 0;
  uint8_t cur = 0;
  for (char c : text) {
    if (c == ' ') continue;
    cur = static_cast<uint8_t>((cur << 1) | (c == '1'));
    if (++n == 8) out.push_back(cur), n = 0, cur = 0;
  }
  if (n) out.push_back(static_cast<uint8_t>(cur << (8 - n)));
  return out;
}

static std::string literal_bits(uint8_t b) {
  std::string s;
  if (b < 0x80) {
    for (int i = 7; i >= 0; --i) s += ((b >> i) & 1) ? '1' : '0';
  } else {
    s = "10";
    for (int i = 6; i >= 0; --i) s += ((b >> i) & 1) ? '1' : '0';
  }
  return s + " ";
}

static bool decode(Decompressor& d, uint8_t flags, const Bytes& in, Bytes* out) {
  out->assign(8192, 0);
  uint32_t n = 0;
  const bool ok = d.decompress(flags, ConstByteView(in.data(), in.size()), ByteView(out->data(), out->size()), &n);
  out->resize(ok ? n : 0);
  return ok;
}

static void test_vectors() {
  // RFC 2118 4.2's literal examples: 0x56 is 01010110, 0xE7 is 101100111.
  CHECK(literal_bits(0x56) == "01010110 " && literal_bits(0xE7) == "101100111 ");
  auto d = std::make_unique<Decompressor>();
  Bytes out;
  CHECK(decode(*d, kFlushed | kCompressed, bits("01010110 101100111"), &out) && out == Bytes({0x56, 0xE7}));

  // "abcabcabc": three literals, then a copy of offset 3 (1111 000011) and length 6 (10 10).
  const Bytes abc = {'a', 'b', 'c', 'a', 'b', 'c', 'a', 'b', 'c'};
  CHECK(bits("01100001 01100010 01100011 1111 000011 10 10") == Bytes({0x61, 0x62, 0x63, 0xF0, 0xE8}));
  auto c = std::make_unique<Compressor>();
  Bytes packed(abc.size());
  Compressor::Packet p;
  CHECK(c->compress(ConstByteView(abc.data(), abc.size()), ByteView(packed.data(), packed.size()), true, &p));
  CHECK(p.flags == (kFlushed | kCompressed) && p.length == 5);
  packed.resize(p.length);
  CHECK(packed == Bytes({0x61, 0x62, 0x63, 0xF0, 0xE8}));
  CHECK(decode(*d, p.flags, packed, &out) && out == abc);

  // RFC 2118 4.2's offsets 3 (1111 000011), 128 (1110 01000000) and 1024 (110 0001011000000), with its lengths 15 (110 111), 120
  // (111110 111000) and 4097 (111111111110 000000000001), over 1100 literals.
  std::string s;
  Bytes expect;
  for (int i = 0; i < 1100; ++i) {
    const uint8_t b = static_cast<uint8_t>((i * 7 + i / 13) & 0xFF);
    s += literal_bits(b);
    expect.push_back(b);
  }
  auto copy = [&](uint32_t offset, uint32_t length) {
    for (uint32_t k = 0; k < length; ++k) expect.push_back(expect[expect.size() - offset]);
  };
  s += "1110 01000000 110 111";
  copy(128, 15);
  s += "110 0001011000000 111110 111000";
  copy(1024, 120);
  s += "1111 000011 111111111110 000000000001";
  copy(3, 4097);
  s += "1111 000001 0";   // (and the shortest copy: offset 1, length 3)
  copy(1, 3);
  CHECK(decode(*d, kFlushed | kCompressed, bits(s), &out) && out == expect);
  // The same three again, but past the end of the history: refused, and nothing is taken until a flushed packet.
  CHECK(!decode(*d, kCompressed, bits("1111 000011 111111111110 111111111111"), &out));
  CHECK(d->needs_flush());
  CHECK(!decode(*d, kCompressed, bits("01100001"), &out));
  CHECK(decode(*d, kFlushed | kCompressed, bits("01100001"), &out) && out == Bytes({'a'}));
  // An offset before the history's start, an offset of 0, and twelve ones in a length: refused.
  CHECK(!decode(*d, kFlushed | kCompressed, bits("01100001 1111 000010 0"), &out));
  CHECK(!decode(*d, kFlushed | kCompressed, bits("01100001 1111 000000 0"), &out));
  CHECK(!decode(*d, kFlushed | kCompressed, bits("01100001 1111 000001 111111111111 000000000000"), &out));
  // A copy cut off by the end of the data: refused.
  CHECK(!decode(*d, kFlushed | kCompressed, bits("01100001 01100010 1111 0000"), &out));
  // An uncompressed packet comes through as it is, even while out of step.
  d->reset();
  CHECK(decode(*d, 0, abc, &out) && out == abc);
  CHECK(d->needs_flush());
  // B: the packet starts at the front of the history, so the previous ones are out of reach.
  CHECK(decode(*d, kFlushed | kCompressed, bits("01100001 01100010 01100011"), &out));
  CHECK(decode(*d, kCompressed, bits("1111 000011 0"), &out) && out == Bytes({'a', 'b', 'c'}));
  CHECK(!decode(*d, kAtFront | kCompressed, bits("01100001 1111 000011 0"), &out));
}

static uint64_t g_seed = 0x9E3779B97F4A7C15ull;
static uint32_t rnd() {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 7;
  g_seed ^= g_seed << 17;
  return static_cast<uint32_t>(g_seed);
}

// Text-like data (words from a small vocabulary) or random bytes.
static Bytes make_packet(size_t n, bool random) {
  static const char* words[] = {"the ", "bell ", "tolls ", "for ", "thee, ", "GET /index.html HTTP/1.1\r\n", "Host: example.com\r\n", "\x45\x00\x05\xdc"};
  Bytes b;
  while (b.size() < n) {
    if (random) {
      b.push_back(static_cast<uint8_t>(rnd()));
    } else {
      const char* w = words[rnd() % 8];
      b.insert(b.end(), w, w + strlen(w));
    }
  }
  b.resize(n);
  return b;
}

static void test_round_trips() {
  auto c = std::make_unique<Compressor>();
  auto d = std::make_unique<Decompressor>();
  uint64_t in_bytes = 0, out_bytes = 0;
  int at_front = 0, uncompressed = 0, flushed = 0;
  for (int i = 0; i < 3000; ++i) {
    const bool random = (i % 17) == 5;
    const size_t n = i % 11 == 0 ? 1 + rnd() % 3 : 40 + rnd() % 1460;
    const Bytes in = make_packet(n, random);
    const bool flush = (i % 101) == 50;
    if ((i % 211) == 7) c->reset();
    Bytes packed(n);
    Compressor::Packet p;
    if (!c->compress(ConstByteView(in.data(), n), ByteView(packed.data(), n), flush, &p)) {
      CHECK(false);
      break;
    }
    CHECK(p.length <= n);
    if (flush) CHECK(p.flags & kFlushed);
    at_front += (p.flags & kAtFront) != 0;
    uncompressed += !(p.flags & kCompressed);
    flushed += (p.flags & kFlushed) != 0;
    packed.resize(p.length);
    Bytes out;
    if (!decode(*d, p.flags, packed, &out) || out != in) {
      printf("packet %d (%zu bytes, flags %02x) did not come back\n", i, n, p.flags);
      CHECK(false);
      break;
    }
    in_bytes += n;
    out_bytes += p.length;
  }
  printf("round trips: %d at the front, %d uncompressed, %d flushed, %llu -> %llu bytes\n", at_front, uncompressed, flushed,
         static_cast<unsigned long long>(in_bytes), static_cast<unsigned long long>(out_bytes));
  CHECK(at_front > 20 && uncompressed > 100 && flushed > 100);
  CHECK(out_bytes * 2 < in_bytes);   // (text compresses well)
  // A packet larger than the history: sent as it is.
  const Bytes big = make_packet(9000, false);
  Bytes packed(big.size());
  Compressor::Packet p;
  CHECK(c->compress(ConstByteView(big.data(), big.size()), ByteView(packed.data(), packed.size()), false, &p));
  CHECK(!(p.flags & kCompressed) && p.length == big.size() && packed == big);
  CHECK(c->flush_pending());
  // An output too small.
  CHECK(!c->compress(ConstByteView(big.data(), big.size()), ByteView(packed.data(), 10), false, &p));
  // One whole history of repeated bytes: the longest copies.
  auto c2 = std::make_unique<Compressor>();
  auto d2 = std::make_unique<Decompressor>();
  const Bytes same(8192, 'x');
  Bytes small(8192);
  CHECK(c2->compress(ConstByteView(same.data(), same.size()), ByteView(small.data(), small.size()), false, &p));
  CHECK((p.flags & kCompressed) && p.length < 16);
  small.resize(p.length);
  Bytes out;
  CHECK(decode(*d2, p.flags, small, &out) && out == same);
}

// Every truncation and every single-bit flip of compressed packets: nothing reads or writes outside its buffers (the sanitizers watch),
// and the decompressor never returns more than its output holds.
static void test_damage() {
  for (int round = 0; round < 6; ++round) {
    auto c = std::make_unique<Compressor>();
    std::vector<std::pair<uint8_t, Bytes>> packets;
    for (int i = 0; i < 4; ++i) {
      const Bytes in = make_packet(200 + rnd() % 800, false);
      Bytes packed(in.size());
      Compressor::Packet p;
      CHECK(c->compress(ConstByteView(in.data(), in.size()), ByteView(packed.data(), packed.size()), false, &p));
      packed.resize(p.length);
      packets.push_back({p.flags, packed});
    }
    const auto& [flags, last] = packets.back();
    auto prime = [&](Decompressor& d) {
      Bytes out;
      for (size_t i = 0; i + 1 < packets.size(); ++i) CHECK(decode(d, packets[i].first, packets[i].second, &out));
    };
    for (size_t cut = 0; cut < last.size(); ++cut) {
      auto d = std::make_unique<Decompressor>();
      prime(*d);
      Bytes out;
      (void)decode(*d, flags, Bytes(last.begin(), last.begin() + cut), &out);
    }
    for (size_t bit = 0; bit < last.size() * 8; bit += 1 + round) {
      auto d = std::make_unique<Decompressor>();
      prime(*d);
      Bytes damaged = last;
      damaged[bit / 8] ^= static_cast<uint8_t>(0x80 >> (bit % 8));
      Bytes out;
      (void)decode(*d, flags, damaged, &out);
      // The flags damaged instead.
      auto d2 = std::make_unique<Decompressor>();
      prime(*d2);
      (void)decode(*d2, static_cast<uint8_t>(flags ^ (0x80 >> (bit % 3))), last, &out);
    }
    // A small output: refused, not overrun.
    auto d = std::make_unique<Decompressor>();
    prime(*d);
    uint8_t tiny[8];
    uint32_t n = 0;
    CHECK(!d->decompress(flags, ConstByteView(last.data(), last.size()), ByteView(tiny), &n) && n == 0);
  }
  // Random garbage.
  for (int i = 0; i < 2000; ++i) {
    auto d = std::make_unique<Decompressor>();
    Bytes junk = make_packet(1 + rnd() % 64, true);
    Bytes out;
    (void)decode(*d, kFlushed | kCompressed, junk, &out);
  }
}

int main() {
  test_vectors();
  test_round_trips();
  test_damage();
  if (g_failed) {
    printf("MppcTest: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
  }
  printf("MppcTest: all passed (%d checks)\n", g_checks);
  return 0;
}
