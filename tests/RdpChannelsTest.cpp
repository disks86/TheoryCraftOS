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

// The RDP client's channels, each against a server end written here from its specification:
//   * RDP 8.0 bulk decompression (MS-RDPEGFX 3.1.9.1) against a compressor written here from the same section: literals (both kinds),
//     matches at every distance class and length class, unencoded runs, history across blocks and wrapping, single and multipart segments;
//   * dynamic virtual channels (MS-RDPEDYC): capabilities 1 to 3, create (known, unknown, refused, duplicate), data in one PDU and in
//     fragments, compressed data, close both ways (a listener closing from inside its message), soft-sync, this end's fragmentation;
//   * display control (MS-RDPEDISP): the caps, a size that settles before it is sent, the limits, one layout at a time;
//   * sound (MS-RDPEA) into an AudioMixer over a fake device: formats, quality mode, training, Wave Info and Wave, Wave2, the confirm's time
//     stamp, volume, pitch, close, the dynamic channel variant;
//   * the microphone (MS-RDPEAI) from an AudioCaptureHub over a fake input;
//   * device redirection (MS-RDPEFS): the announce sequence, the device list (drive and printer), every drive request against a folder of
//     this host (a file system written here on POSIX calls), with the reply layouts byte for byte, and a print job into a fake printer;
//   * every parser with its input cut short and with bits flipped: no read out of bounds (ASan), no leak, no hang.
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <algorithm>
#include <deque>
#include <utility>
#include <atomic>
#include <map>
#include <thread>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>
#include "Audio/AudioCaptureHub.hpp"
#include "Document/Xps/XpsEasyPrint.hpp"
#include "Audio/AudioMixer.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Hardware/Printer/IPrinter.hpp"
#include "Media/Zip.hpp"
#include "Network/RemoteDesktop/EasyPrint.hpp"
#include "Network/RemoteDesktop/Rdp/Rdp8Bulk.hpp"
#include "Network/RemoteDesktop/Rdp/RdpAudioInput.hpp"
#include "Network/RemoteDesktop/Rdp/RdpChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDevices.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDisplayControl.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDrive.hpp"
#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpMultitransport.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSerial.hpp"
#include "Network/RemoteDesktop/Rdp/RdpShortNames.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSound.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSmartCard.hpp"
#include "Network/RemoteDesktop/Rdp/RdpXps.hpp"
#include "FakeSmartCard.hpp"

using namespace network::remote;
using namespace network::remote::rdp;
using Bytes = std::vector<uint8_t>;

// A clock the smart-card tests move (time-outs of waiting calls).
namespace hardware_clock {
uint64_t now_us = 1000000;
}
namespace hardware {
uint64_t uptime_us() { return hardware_clock::now_us; }
}  // namespace hardware

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override {
    if (!size) return nullptr;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    const uint64_t align = alignment < 16 ? 16 : alignment;   // (aligned_alloc wants a size that is a multiple of the alignment)
    return aligned_alloc(align, (size + align - 1) / align * align);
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

void le16(Bytes& v, uint32_t x) { v.push_back(uint8_t(x)), v.push_back(uint8_t(x >> 8)); }
void le32(Bytes& v, uint32_t x) { le16(v, x & 0xFFFF), le16(v, x >> 16); }
void le64(Bytes& v, uint64_t x) { le32(v, uint32_t(x)), le32(v, uint32_t(x >> 32)); }
void add(Bytes& v, const Bytes& more) { v.insert(v.end(), more.begin(), more.end()); }
uint32_t get16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t get32(const uint8_t* p) { return get16(p) | (get16(p + 2) << 16); }
uint64_t get64(const uint8_t* p) { return get32(p) | (uint64_t(get32(p + 4)) << 32); }
Bytes utf16(const std::string& s, bool zero = false) {
  Bytes v;
  for (char c : s) le16(v, uint8_t(c));
  if (zero) le16(v, 0);
  return v;
}
std::string from_utf16(const uint8_t* p, size_t bytes) {
  std::string s;
  for (size_t i = 0; i + 1 < bytes; i += 2) {
    const uint32_t c = get16(p + i);
    if (!c) break;
    s += char(c);
  }
  return s;
}
ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
Bytes bytes_of(ConstByteView v) { return Bytes(v.data(), v.data() + v.size()); }
Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }

// The session's end of the channels: what is sent, the time, the failure.
struct FakeHost final : IChannelHost {
  explicit FakeHost(TestAllocator& a) : a(a) {}
  TestAllocator& a;
  uint64_t now = 1000;
  std::vector<std::pair<uint16_t, Bytes>> sent;
  SessionError error = SessionError::None;
  std::string failure;
  allocators::IAllocator& channel_allocator() override { return a; }
  bool send_channel(uint16_t channel_id, ConstByteView message) override {
    sent.emplace_back(channel_id, bytes_of(message));
    return true;
  }
  uint64_t channel_now_ms() override { return now; }
  bool channel_fail(SessionError e, StringView detail) override {
    if (error == SessionError::None) error = e, failure.assign(detail.data(), detail.size());
    return false;
  }
  void reset() {
    sent.clear();
    error = SessionError::None;
    failure.clear();
  }
};

// A pseudo-random stream for the damage runs.
struct Xorshift {
  uint64_t s;
  explicit Xorshift(uint64_t seed) : s(seed | 1) {}
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return uint32_t(s);
  }
};

// Each truncation of `m`, and `flips` copies with a bit flipped, through `feed` (which builds a fresh receiver each time).
template <class F>
void damage(const Bytes& m, uint32_t flips, uint64_t seed, F&& feed) {
  for (size_t n = 0; n < m.size(); ++n) feed(Bytes(m.begin(), m.begin() + long(n)));
  Xorshift r(seed);
  for (uint32_t i = 0; i < flips && !m.empty(); ++i) {
    Bytes copy = m;
    const uint32_t bit = r.next() % uint32_t(m.size() * 8);
    copy[bit / 8] ^= uint8_t(1u << (bit % 8));
    feed(copy);
  }
}

// --- RDP 8.0 bulk compression, written from MS-RDPEGFX 3.1.9.1 --------------------------------------------------------------------------

struct BitWriter {
  Bytes out;
  uint32_t used = 0;   // bits of the last byte used
  void put(uint32_t value, uint32_t count) {
    for (uint32_t i = count; i-- > 0;) {
      if (used == 0 || used == 8) out.push_back(0), used = 0;
      out.back() |= uint8_t(((value >> i) & 1) << (7 - used));
      ++used;
    }
  }
  void align() { used = used ? 8 : 0; }
  void raw(const uint8_t* p, size_t n) {
    align();
    out.insert(out.end(), p, p + n);
    used = n ? 8 : used;
  }
  Bytes finish() {
    Bytes v = out;
    v.push_back(uint8_t(out.empty() || used == 8 ? 0 : 8 - used));   // the padding bits of the last byte
    return v;
  }
};

struct Rdp8Compressor {
  size_t window;
  std::vector<uint8_t> all;   // everything this compressor has seen (the history is its tail)
  explicit Rdp8Compressor(size_t w) : window(w) {}

  static void literal(BitWriter& w, uint8_t b) {
    static const std::map<uint8_t, std::pair<uint32_t, uint32_t>> kSpecial = {
        {0x00, {0x18, 5}}, {0x01, {0x19, 5}}, {0x02, {0x34, 6}}, {0x03, {0x35, 6}}, {0xFF, {0x36, 6}}, {0x04, {0x6E, 7}}, {0x05, {0x6F, 7}},
        {0x06, {0x70, 7}}, {0x07, {0x71, 7}}, {0x08, {0x72, 7}}, {0x09, {0x73, 7}}, {0x0A, {0x74, 7}}, {0x0B, {0x75, 7}}, {0x3A, {0x76, 7}},
        {0x3B, {0x77, 7}}, {0x3C, {0x78, 7}}, {0x3D, {0x79, 7}}, {0x3E, {0x7A, 7}}, {0x3F, {0x7B, 7}}, {0x40, {0x7C, 7}}, {0x80, {0x7D, 7}},
        {0x0C, {0xFC, 8}}, {0x38, {0xFD, 8}}, {0x39, {0xFE, 8}}, {0x66, {0xFF, 8}}};
    auto it = kSpecial.find(b);
    if (it != kSpecial.end()) return w.put(it->second.first, it->second.second);
    w.put(0, 1);
    w.put(b, 8);
  }
  static void distance(BitWriter& w, uint32_t d) {
    struct D {
      uint32_t base, bits, code, length;
    };
    static const D kDistances[] = {{0, 5, 0x11, 5},           {32, 7, 0x12, 5},         {160, 9, 0x13, 5},        {672, 10, 0x14, 5},
                                   {1696, 12, 0x15, 5},       {5792, 14, 0x2C, 6},      {22176, 15, 0x2D, 6},     {54944, 18, 0x5C, 7},
                                   {317088, 20, 0x5D, 7},     {1365664, 20, 0xBC, 8},   {2414240, 21, 0xBD, 8},   {4511392, 22, 0x17C, 9},
                                   {8705696, 23, 0x17D, 9},   {17094304, 24, 0x17E, 9}};
    const D* pick = &kDistances[0];
    for (const D& k : kDistances)
      if (k.base <= d) pick = &k;
    w.put(pick->code, pick->length);
    w.put(d - pick->base, pick->bits);
  }
  static void length(BitWriter& w, uint32_t n) {
    if (n == 3) return w.put(0, 1);
    // 4 << j <= n < 8 << j: "1", j ones, "0", then n - (4 << j) in j + 2 bits.
    uint32_t j = 0;
    while ((8u << j) <= n) ++j;
    w.put(1, 1);
    for (uint32_t k = 0; k < j; ++k) w.put(1, 1);
    w.put(0, 1);
    w.put(n - (4u << j), j + 2);
  }
  // A compressed block of `in`: matches against the history where they are three bytes or longer, raw runs where `raw_runs` asks, literals
  // for the rest.
  Bytes compress(const Bytes& in, uint8_t type, bool raw_runs = false) {
    BitWriter w;
    const size_t base = all.size();
    all.insert(all.end(), in.begin(), in.end());
    size_t i = 0;
    while (i < in.size()) {
      const size_t at = base + i;
      if (raw_runs && i % 97 == 0 && in.size() - i > 10) {
        const uint32_t n = 7;
        distance(w, 0);
        w.put(n, 15);
        w.raw(&all[at], n);
        i += n;
        continue;
      }
      size_t best = 0, best_d = 0;
      const size_t lo = at > window ? at - window : 0;
      for (size_t p = at; p-- > lo;) {
        size_t n = 0;
        while (i + n < in.size() && n < 4000 && all[p + n] == all[at + n]) ++n;   // (may run into what it writes: an overlapping match)
        if (n > best) best = n, best_d = at - p;
        if (best >= 64) break;
        if (at - p > 4096) break;   // (enough for the test data; the long distances are made on purpose below)
      }
      if (best >= 3) {
        distance(w, uint32_t(best_d));
        length(w, uint32_t(best));
        i += best;
      } else {
        literal(w, all[at]);
        ++i;
      }
    }
    Bytes block = {uint8_t(type | 0x20)};
    add(block, w.finish());
    return block;
  }
  // A block that is one match at `d` of `n` bytes (for the far distances).
  Bytes match_block(uint32_t d, uint32_t n, uint8_t type) {
    BitWriter w;
    distance(w, d);
    length(w, n);
    for (uint32_t k = 0; k < n; ++k) all.push_back(all[all.size() - d]);
    Bytes block = {uint8_t(type | 0x20)};
    add(block, w.finish());
    return block;
  }
  Bytes plain(const Bytes& in, uint8_t type) {
    all.insert(all.end(), in.begin(), in.end());
    Bytes block = {type};
    add(block, in);
    return block;
  }
};

Bytes sample_text(size_t n, uint32_t seed) {
  static const char* kWords[] = {"remote ", "desktop ", "channel ", "the ", "a ", "graphics ", "pipeline ", "\x00\x01\x02", "\xFF\xFF", "\x0C\x38\x39\x66"};
  Xorshift r(seed);
  Bytes v;
  while (v.size() < n) {
    const char* w = kWords[r.next() % 10];
    const size_t len = (w[0] == 0) ? 3 : strlen(w);
    v.insert(v.end(), w, w + len);
    if (r.next() % 5 == 0) v.push_back(uint8_t(r.next()));
  }
  v.resize(n);
  return v;
}

void test_rdp8() {
  TestAllocator a;
  {
    Rdp8Decompressor d(a, Rdp8Decompressor::kLiteHistorySize);
    CHECK(d.initialize());
    Rdp8Compressor c(Rdp8Decompressor::kLiteHistorySize);
    // Blocks one after the other: each may refer back into the ones before (one history), plain blocks too.
    for (uint32_t round = 0; round < 12; ++round) {
      const Bytes in = sample_text(300 + round * 211, round);
      const Bytes block = round % 4 == 3 ? c.plain(in, 0x06) : c.compress(in, 0x06, round % 3 == 1);
      ByteBuffer out(a);
      CHECK(d.decompress_bulk(view(block), &out) == Rdp8Status::Ok);
      CHECK(bytes_of(out.view()) == in);
    }
    // An overlapping match: one byte, then a run of it.
    {
      Bytes in(500, 'z');
      const Bytes block = c.compress(in, 0x06);
      CHECK(block.size() < 20);
      ByteBuffer out(a);
      CHECK(d.decompress_bulk(view(block), &out) == Rdp8Status::Ok && bytes_of(out.view()) == in);
    }
    // A match farther back than the history (8192): not valid.
    {
      BitWriter w;
      Rdp8Compressor::distance(w, 9000);
      Rdp8Compressor::length(w, 3);
      Bytes block = {0x26};
      add(block, w.finish());
      ByteBuffer out(a);
      CHECK(d.decompress_bulk(view(block), &out) == Rdp8Status::Invalid);
    }
    // The wrong type, a padding count over 7, nothing at all.
    ByteBuffer out(a);
    CHECK(d.decompress_bulk(view(Bytes{0x21, 0x00, 0x00}), &out) == Rdp8Status::Invalid);
    CHECK(d.decompress_bulk(view(Bytes{0x26, 0x00, 0x08}), &out) == Rdp8Status::Invalid);
    CHECK(d.decompress_bulk(ConstByteView(), &out) == Rdp8Status::Invalid);
    CHECK(d.decompress_bulk(view(Bytes{0x26, 0x00}), &out) == Rdp8Status::Ok && out.size() == 0);   // (an empty compressed block)
  }
  {   // The graphics history (2.5 MB): far distances, every distance class, and a long match.
    Rdp8Decompressor d(a);
    CHECK(d.initialize());
    Rdp8Compressor c(Rdp8Decompressor::kHistorySize);
    Bytes big(2400000);
    Xorshift r(7);
    for (auto& b : big) b = uint8_t(r.next());
    size_t done = 0;
    while (done < big.size()) {
      const size_t n = std::min<size_t>(60000, big.size() - done);
      const Bytes block = c.plain(Bytes(big.begin() + long(done), big.begin() + long(done + n)), 0x04);
      ByteBuffer out(a);
      CHECK(d.decompress_bulk(view(block), &out) == Rdp8Status::Ok && out.size() == n);
      done += n;
    }
    for (uint32_t distance : {1u, 31u, 32u, 159u, 160u, 671u, 672u, 1695u, 1696u, 5791u, 5792u, 22175u, 22176u, 54943u, 54944u, 317087u, 317088u, 1365663u,
                              1365664u, 2414239u, 2414240u, 2499999u}) {
      for (uint32_t length : {3u, 4u, 7u, 8u, 15u, 16u, 300u, 4095u, 4096u, 60000u}) {
        const Bytes block = c.match_block(distance, length, 0x04);
        ByteBuffer out(a);
        const Rdp8Status s = d.decompress_bulk(view(block), &out);
        CHECK(s == Rdp8Status::Ok);
        CHECK(s == Rdp8Status::Ok && bytes_of(out.view()) == Bytes(c.all.end() - long(length), c.all.end()));
      }
    }
    // More than 65535 bytes from one block: not valid.
    BitWriter w;
    Rdp8Compressor::distance(w, 1);
    Rdp8Compressor::length(w, 65535);
    Rdp8Compressor::distance(w, 1);
    Rdp8Compressor::length(w, 3);
    Bytes block = {0x24};
    add(block, w.finish());
    ByteBuffer out(a);
    CHECK(d.decompress_bulk(view(block), &out) == Rdp8Status::TooLarge);
  }
  {   // Segmented: one segment, and several (RDP_SEGMENTED_DATA with RDP_DATA_SEGMENTs).
    Rdp8Decompressor d(a);
    CHECK(d.initialize());
    Rdp8Compressor c(Rdp8Decompressor::kHistorySize);
    const Bytes one = sample_text(1000, 3);
    Bytes single = {0xE0};
    add(single, c.compress(one, 0x04));
    ByteBuffer out(a);
    CHECK(d.decompress_segmented(view(single), &out, 1 << 20) == Rdp8Status::Ok && bytes_of(out.view()) == one);
    Bytes multi = {0xE1}, expected;
    le16(multi, 3);
    const Bytes parts[3] = {sample_text(700, 4), sample_text(900, 5), sample_text(40, 6)};
    le32(multi, 1640);
    for (const Bytes& p : parts) {
      const Bytes s = c.compress(p, 0x04);
      le32(multi, uint32_t(s.size()));
      add(multi, s);
      add(expected, p);
    }
    out.clear();
    CHECK(d.decompress_segmented(view(multi), &out, 1 << 20) == Rdp8Status::Ok && bytes_of(out.view()) == expected);
    out.clear();
    CHECK(d.decompress_segmented(view(multi), &out, 1000) == Rdp8Status::TooLarge);
    Bytes wrong_total = multi;
    wrong_total[3] ^= 1;
    out.clear();
    CHECK(d.decompress_segmented(view(wrong_total), &out, 1 << 20) != Rdp8Status::Ok);
  }
  {   // Truncated and with bits flipped: never out of bounds, never more than a segment's output.
    Rdp8Compressor c(Rdp8Decompressor::kLiteHistorySize);
    Bytes stream = c.compress(sample_text(800, 9), 0x06, true);
    damage(stream, 3000, 11, [&](const Bytes& m) {
      Rdp8Decompressor d(a, Rdp8Decompressor::kLiteHistorySize);
      if (!d.initialize()) return;
      ByteBuffer out(a);
      const Rdp8Status s = d.decompress_bulk(view(m), &out);
      CHECK(out.size() <= Rdp8Decompressor::kMaxSegmentOutput);
      (void)s;
    });
    Bytes multi = {0xE1};
    le16(multi, 2);
    le32(multi, 1200);
    Rdp8Compressor c2(Rdp8Decompressor::kHistorySize);
    for (int k = 0; k < 2; ++k) {
      const Bytes s = c2.compress(sample_text(600, 20 + k), 0x04);
      le32(multi, uint32_t(s.size()));
      add(multi, s);
    }
    damage(multi, 2000, 12, [&](const Bytes& m) {
      Rdp8Decompressor d(a);
      if (!d.initialize()) return;
      ByteBuffer out(a);
      (void)d.decompress_segmented(view(m), &out, 1 << 20);
    });
  }
  CHECK(a.live == 0);
}

// --- dynamic virtual channels -----------------------------------------------------------------------------------------------------------

// The UDP tunnels as the dynamic channels see them: which are ready, how large a PDU they take, what was sent and switched.
struct FakeTunnels final : IDvcTunnels {
  bool ready[4] = {false, true, false, true};
  uint32_t max_pdu = 500;
  std::vector<std::pair<uint32_t, Bytes>> sent;
  std::vector<uint32_t> switched;
  bool dvc_tunnel_ready(uint32_t type) const override { return type < 4 && ready[type]; }
  uint32_t dvc_tunnel_max_pdu(uint32_t type) const override { return type == 3 ? max_pdu : 1600; }
  bool dvc_tunnel_send(uint32_t type, ConstByteView pdu) override {
    sent.emplace_back(type, Bytes(pdu.data(), pdu.data() + pdu.size()));
    return true;
  }
  void dvc_tunnel_switched(uint32_t type) override { switched.push_back(type); }
};

struct RecordingListener final : IDynamicChannelListener {
  bool accept = true, close_in_message = false, fail_in_message = false;
  std::vector<uint32_t> opened, closed;
  std::vector<Bytes> messages;
  bool dvc_opened(DynamicChannels&, uint32_t id) override {
    if (accept) opened.push_back(id);
    return accept;
  }
  bool dvc_message(DynamicChannels& channels, uint32_t id, ConstByteView message) override {
    messages.push_back(bytes_of(message));
    if (close_in_message) return channels.close(id);
    return !fail_in_message;
  }
  void dvc_closed(DynamicChannels&, uint32_t id) override { closed.push_back(id); }
};

Bytes caps_pdu(uint16_t version) {
  Bytes m = {0x50, 0x00};
  le16(m, version);
  if (version >= 2) le16(m, 100), le16(m, 200), le16(m, 300), le16(m, 400);
  return m;
}
Bytes create_pdu(uint32_t id, const std::string& name, uint8_t priority = 0) {
  const uint8_t cb = id <= 0xFF ? 0 : id <= 0xFFFF ? 1 : 2;
  Bytes m = {uint8_t(0x10 | (priority << 2) | cb)};
  if (cb == 0) m.push_back(uint8_t(id));
  else if (cb == 1) le16(m, id);
  else le32(m, id);
  add(m, text(name));
  m.push_back(0);
  return m;
}
Bytes data_pdu(uint8_t command, uint32_t id, const Bytes& data, uint32_t total = 0) {
  const uint8_t cb = id <= 0xFF ? 0 : id <= 0xFFFF ? 1 : 2;
  const uint8_t len = total <= 0xFF ? 0 : total <= 0xFFFF ? 1 : 2;
  const bool first = command == 2 || command == 6;
  Bytes m = {uint8_t((command << 4) | (first ? len << 2 : 0) | cb)};
  if (cb == 0) m.push_back(uint8_t(id));
  else if (cb == 1) le16(m, id);
  else le32(m, id);
  if (first) {
    if (len == 0) m.push_back(uint8_t(total));
    else if (len == 1) le16(m, total);
    else le32(m, total);
  }
  add(m, data);
  return m;
}

void test_dynamic_channels() {
  TestAllocator a;
  {
    FakeHost host(a);
    RecordingListener display, other;   // (listeners outlive the channels)
    DynamicChannels dvc(a, host);
    CHECK(dvc.initialize());
    CHECK(dvc.add_listener("Microsoft::Windows::RDS::DisplayControl", display));
    CHECK(dvc.add_listener("ECHO", other));
    CHECK(!dvc.add_listener("ECHO", other));   // (a name once)
    dvc.channel_joined(1005);
    // Nothing before the capabilities.
    CHECK(!dvc.channel_message(view(create_pdu(1, "ECHO"))));
    CHECK(host.error == SessionError::Protocol);
    host.reset();
  }
  for (uint16_t version : {1, 2, 3, 7}) {
    FakeHost host(a);
    DynamicChannels dvc(a, host);
    CHECK(dvc.initialize());
    dvc.channel_joined(1005);
    CHECK(dvc.channel_message(view(caps_pdu(version))));
    const uint16_t agreed = version < 3 ? version : 3;
    CHECK(host.sent.size() == 1 && host.sent[0].first == 1005 && host.sent[0].second == Bytes({0x50, 0x00, uint8_t(agreed), 0x00}));
    CHECK(dvc.version() == agreed);
    CHECK(dvc.priority_charge(0) == (version >= 2 ? 100 : 0) && dvc.priority_charge(3) == (version >= 2 ? 400 : 0));
  }
  {
    FakeHost host(a);
    RecordingListener echo, picky;
    DynamicChannels dvc(a, host);
    picky.accept = false;
    CHECK(dvc.initialize() && dvc.add_listener("ECHO", echo) && dvc.add_listener("PICKY", picky));
    dvc.channel_joined(1005);
    CHECK(dvc.channel_message(view(caps_pdu(3))));
    host.sent.clear();
    // Known: opened (status 0); unknown: refused with STATUS_UNSUCCESSFUL; refused by its listener; an id that is in use.
    CHECK(dvc.channel_message(view(create_pdu(7, "ECHO", 2))));
    CHECK(host.sent.back().second == Bytes({0x10, 7, 0, 0, 0, 0}));
    CHECK(echo.opened == std::vector<uint32_t>{7} && dvc.is_open(7) && dvc.priority_of(7) == 2 && dvc.channel_name_of(7).equals("ECHO"));
    CHECK(dvc.channel_message(view(create_pdu(8, "Microsoft::Windows::RDS::Graphics"))));
    CHECK(host.sent.back().second == Bytes({0x10, 8, 0x01, 0x00, 0x00, 0xC0}));
    CHECK(dvc.channel_message(view(create_pdu(9, "PICKY"))));
    CHECK(host.sent.back().second == Bytes({0x10, 9, 0x01, 0x00, 0x00, 0xC0}) && !dvc.is_open(9));
    CHECK(dvc.channel_message(view(create_pdu(7, "ECHO"))));
    CHECK(host.sent.back().second == Bytes({0x10, 7, 0x01, 0x00, 0x00, 0xC0}) && echo.opened.size() == 1);
    // Two- and four-byte ids.
    CHECK(dvc.channel_message(view(create_pdu(0x1234, "ECHO"))));
    CHECK(host.sent.back().second == Bytes({0x11, 0x34, 0x12, 0, 0, 0, 0}));
    CHECK(dvc.channel_message(view(create_pdu(0x12345678, "ECHO"))));
    CHECK(host.sent.back().second == Bytes({0x12, 0x78, 0x56, 0x34, 0x12, 0, 0, 0, 0}));
    // Data in one PDU; in fragments (Data First with the length, then Data); compressed; to a channel that is not open (dropped).
    CHECK(dvc.channel_message(view(data_pdu(3, 7, text("hello")))));
    CHECK(echo.messages.back() == text("hello"));
    CHECK(dvc.channel_message(view(data_pdu(2, 0x1234, text("abc"), 9))));
    CHECK(dvc.channel_message(view(data_pdu(3, 0x1234, text("def")))));
    CHECK(echo.messages.size() == 1);
    CHECK(dvc.channel_message(view(data_pdu(3, 0x1234, text("ghi")))));
    CHECK(echo.messages.size() == 2 && echo.messages.back() == text("abcdefghi"));
    {
      Bytes big = sample_text(70000, 2);
      CHECK(dvc.channel_message(view(data_pdu(2, 0x12345678, Bytes(big.begin(), big.begin() + 1000), uint32_t(big.size())))));
      for (size_t at = 1000; at < big.size(); at += 1590)
        CHECK(dvc.channel_message(view(data_pdu(3, 0x12345678, Bytes(big.begin() + long(at), big.begin() + long(std::min(big.size(), at + 1590)))))));
      CHECK(echo.messages.back() == big);
    }
    CHECK(dvc.channel_message(view(data_pdu(3, 99, text("lost")))));
    Rdp8Compressor c(Rdp8Decompressor::kLiteHistorySize);
    const Bytes words = sample_text(1200, 5);
    CHECK(dvc.channel_message(view(data_pdu(7, 7, c.compress(words, 0x06)))));
    CHECK(echo.messages.back() == words);
    const Bytes more = sample_text(900, 6);
    const Bytes compressed = c.compress(more, 0x06);
    CHECK(dvc.channel_message(view(data_pdu(6, 7, compressed, uint32_t(more.size() + 5)))));
    CHECK(dvc.channel_message(view(data_pdu(3, 7, text("12345")))));
    CHECK(echo.messages.back().size() == more.size() + 5 && std::equal(more.begin(), more.end(), echo.messages.back().begin()));
    // A message longer than its Data First said, and a second Data First inside a message: protocol errors.
    CHECK(dvc.channel_message(view(data_pdu(2, 7, text("ab"), 3))));
    CHECK(!dvc.channel_message(view(data_pdu(3, 7, text("cd")))));
    CHECK(host.error == SessionError::Protocol);
    host.reset();
    // Soft-Sync: a request with a channel list; the answer has no tunnels.
    {
      Bytes sync = {0x80, 0x00};
      le32(sync, 0);
      le16(sync, 0x0003);
      le16(sync, 1);
      le32(sync, 1), le16(sync, 1), le32(sync, 7);
      sync[2] = uint8_t(sync.size());
      CHECK(dvc.channel_message(view(sync)));
      CHECK(host.sent.back().second == Bytes({0x90, 0x00, 0, 0, 0, 0}));
      Bytes bad = sync;
      bad[2] ^= 1;
      CHECK(!dvc.channel_message(view(bad)));
      host.reset();
    }
    // Soft-Sync with tunnels ready: the reliable one (no channels) and the lossy one (channel 7) switched to, in the order listed, and a
    // tunnel that is not ready (type 1 made not ready below) left out; channel 7 then sends on the lossy tunnel in PDUs of its size and
    // takes its PDUs from there, a message whose pieces were lost dropped there without an error; when the tunnel goes, TCP again.
    {
      FakeTunnels tunnels;
      dvc.set_tunnels(&tunnels);
      Bytes sync = {0x80, 0x00};
      le32(sync, 0);
      le16(sync, 0x0003);
      le16(sync, 2);
      le32(sync, 1), le16(sync, 0);
      le32(sync, 3), le16(sync, 1), le32(sync, 7);
      sync[2] = uint8_t(sync.size());
      CHECK(dvc.channel_message(view(sync)));
      CHECK(host.sent.back().second == Bytes({0x90, 0x00, 2, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0}));
      CHECK(tunnels.switched == std::vector<uint32_t>({1, 3}) && dvc.tunnel_of(7) == 3 && dvc.tunnel_of(0x1234) == 0);
      const size_t tcp_before = host.sent.size();
      const Bytes message = sample_text(1200, 3);
      CHECK(dvc.send(7, view(message)));
      CHECK(host.sent.size() == tcp_before && tunnels.sent.size() == 3);
      Bytes joined;
      for (size_t i = 0; i < tunnels.sent.size(); ++i) {
        const Bytes& p = tunnels.sent[i].second;
        CHECK(tunnels.sent[i].first == 3 && p.size() <= 500);
        joined.insert(joined.end(), p.begin() + (i == 0 ? 4 : 2), p.end());
      }
      CHECK(joined == message);
      CHECK(dvc.channel_message(view(data_pdu(3, 7, text("c")))));   // (the end of the message the errors above left open)
      const size_t before = echo.messages.size();
      CHECK(dvc.tunnel_message(3, view(data_pdu(3, 7, text("via udp")))));
      CHECK(echo.messages.size() == before + 1 && echo.messages.back() == text("via udp"));
      CHECK(dvc.tunnel_message(3, view(data_pdu(2, 7, text("ab"), 10))));    // (a Data First whose Data PDUs were lost...)
      CHECK(dvc.tunnel_message(3, view(data_pdu(2, 7, text("xyz"), 3))));    // (...and the next message: no error)
      CHECK(dvc.tunnel_message(3, view(data_pdu(2, 7, text("abc"), 5))));
      CHECK(dvc.tunnel_message(3, view(data_pdu(3, 7, text("defghi")))));    // (longer than said: dropped on the lossy tunnel)
      CHECK(host.error == SessionError::None && echo.messages.back() == text("xyz"));
      dvc.tunnel_closed(3);
      CHECK(dvc.send(7, view(text("tcp"))) && host.sent.size() == tcp_before + 1 && dvc.tunnel_of(7) == 0);
      // A tunnel not ready is not switched to.
      tunnels.ready[1] = false;
      tunnels.switched.clear();
      CHECK(dvc.channel_message(view(sync)));
      CHECK(host.sent.back().second == Bytes({0x90, 0x00, 1, 0, 0, 0, 3, 0, 0, 0}) && tunnels.switched == std::vector<uint32_t>({3}));
      dvc.tunnel_closed(3);
      dvc.set_tunnels(nullptr);
      host.reset();
    }
    // This end's messages: one Data PDU when it fits, else Data First and Data PDUs of at most 1600 bytes.
    host.sent.clear();
    CHECK(dvc.send(7, view(text("pong"))));
    CHECK(host.sent.size() == 1 && host.sent[0].second == Bytes({0x30, 7, 'p', 'o', 'n', 'g'}));
    host.sent.clear();
    const Bytes long_message = sample_text(5000, 8);
    CHECK(dvc.send(0x1234, view(long_message)));
    {
      CHECK(host.sent.size() == 4);
      Bytes joined;
      for (size_t i = 0; i < host.sent.size(); ++i) {
        const Bytes& p = host.sent[i].second;
        CHECK(p.size() <= 1600);
        if (i == 0) {
          CHECK(p[0] == (0x20 | (1 << 2) | 1) && get16(&p[1]) == 0x1234 && get16(&p[3]) == 5000);
          joined.insert(joined.end(), p.begin() + 5, p.end());
        } else {
          CHECK(p[0] == 0x31 && get16(&p[1]) == 0x1234);
          joined.insert(joined.end(), p.begin() + 3, p.end());
        }
      }
      CHECK(joined == long_message);
    }
    // Close from the server: answered with Close, the listener told. Close from this end, and a listener that closes from its message.
    host.sent.clear();
    CHECK(dvc.channel_message(view(Bytes{0x40, 7})));
    CHECK(host.sent.back().second == Bytes({0x40, 7}) && !dvc.is_open(7) && echo.closed == std::vector<uint32_t>{7});
    CHECK(dvc.close(0x1234));
    CHECK(host.sent.back().second == Bytes({0x41, 0x34, 0x12}) && !dvc.is_open(0x1234));
    echo.close_in_message = true;
    CHECK(dvc.channel_message(view(data_pdu(3, 0x12345678, text("bye")))));
    CHECK(!dvc.is_open(0x12345678) && host.sent.back().second == Bytes({0x42, 0x78, 0x56, 0x34, 0x12}));
    CHECK(echo.closed.size() == 3);
    // The answer to this end's Close: nothing more.
    host.sent.clear();
    CHECK(dvc.channel_message(view(Bytes{0x40, 7})) && host.sent.empty());
    // A version 2 server sending compressed data: an error.
    FakeHost host2(a);
    DynamicChannels old(a, host2);
    CHECK(old.initialize() && old.add_listener("ECHO", echo));
    old.channel_joined(1);
    CHECK(old.channel_message(view(caps_pdu(2))) && old.channel_message(view(create_pdu(3, "ECHO"))));
    CHECK(!old.channel_message(view(data_pdu(7, 3, c.compress(words, 0x06)))));
    echo.close_in_message = false;
  }
  {   // Every PDU kind cut short and with bits flipped.
    Rdp8Compressor c(Rdp8Decompressor::kLiteHistorySize);
    std::vector<Bytes> pdus = {caps_pdu(1), caps_pdu(3), create_pdu(5, "ECHO"), create_pdu(0x4321, "ECHO"), data_pdu(3, 5, text("data")),
                               data_pdu(2, 5, text("12"), 4), data_pdu(7, 5, c.compress(sample_text(300, 1), 0x06)), Bytes{0x40, 5}};
    Bytes sync = {0x80, 0x00, 18, 0, 0, 0, 3, 0, 1, 0, 1, 0, 0, 0, 1, 0, 5, 0, 0, 0};
    sync[2] = uint8_t(sync.size());
    pdus.push_back(sync);
    uint64_t seed = 1;
    for (const Bytes& p : pdus)
      damage(p, 300, seed++, [&](const Bytes& m) {
        FakeHost host(a);
        RecordingListener echo;
        DynamicChannels dvc(a, host);
        if (!dvc.initialize() || !dvc.add_listener("ECHO", echo)) return;
        dvc.channel_joined(1);
        if (m.empty() || m[0] >> 4 != 5) {
          (void)dvc.channel_message(view(caps_pdu(3)));
          (void)dvc.channel_message(view(create_pdu(5, "ECHO")));
          (void)dvc.channel_message(view(create_pdu(0x4321, "ECHO")));
        }
        (void)dvc.channel_message(view(m));
        (void)dvc.channel_message(view(data_pdu(3, 5, text("after"))));
      });
  }
  CHECK(a.live == 0);
}

// --- the static channel set: chunks, suspend and resume ----------------------------------------------------------------------------------

// A static channel chunk as it comes off the wire (CHANNEL_PDU_HEADER and data), handed to the set as the session does once it has read
// the header (and bulk decompressed the data, which these chunks are not).
bool receive_chunk(RdpChannelSet& set, uint16_t id, ConstByteView chunk) {
  if (chunk.size() < 8) return false;
  const uint32_t total = uint32_t(chunk[0]) | uint32_t(chunk[1]) << 8 | uint32_t(chunk[2]) << 16 | uint32_t(chunk[3]) << 24;
  const uint32_t flags = uint32_t(chunk[4]) | uint32_t(chunk[5]) << 8 | uint32_t(chunk[6]) << 16 | uint32_t(chunk[7]) << 24;
  return set.receive(id, total, flags, chunk.subview(8, chunk.size() - 8));
}

void test_channel_set() {
  TestAllocator a;
  FakeHost host(a);
  SessionEnvironment env;
  SessionSettings settings;
  {
    RdpChannelSet set(a, host, env, settings);
    CHECK(set.initialize());
    // Without a mixer, files or printers: only drdynvc (display control lives on it).
    CHECK(set.static_count() == 1 && strcmp(set.static_name(0), "drdynvc") == 0);
    CHECK((set.static_options(0) & 0x80000000u) && !(set.static_options(0) & 0x00800000u));
    CHECK(set.info_flags(0) == 0x00080000u);   // no sound: INFO_NOAUDIOPLAYBACK
    set.set_static_id(0, 1005);
    set.joined(1005, true);
    CHECK(set.owns(1005) && !set.owns(1004) && !set.owns(0));
    auto chunk = [](uint32_t total, uint32_t flags, const Bytes& data) {
      Bytes m;
      le32(m, total), le32(m, flags), add(m, data);
      return m;
    };
    // The capabilities in two chunks.
    const Bytes caps = caps_pdu(3);
    CHECK(receive_chunk(set, 1005, view(chunk(uint32_t(caps.size()), 0x01, Bytes(caps.begin(), caps.begin() + 2)))));
    CHECK(host.sent.empty());
    CHECK(receive_chunk(set, 1005, view(chunk(uint32_t(caps.size()), 0x02, Bytes(caps.begin() + 2, caps.end())))));
    CHECK(host.sent.size() == 1 && host.sent[0].second == Bytes({0x50, 0, 3, 0}));
    // Suspended: what the channels send waits for the resume.
    CHECK(receive_chunk(set, 1005, view(chunk(0, 0x20, {}))));
    const Bytes create = create_pdu(2, "Microsoft::Windows::RDS::DisplayControl");
    CHECK(receive_chunk(set, 1005, view(chunk(uint32_t(create.size()), 0x03, create))));
    CHECK(host.sent.size() == 1);
    CHECK(receive_chunk(set, 1005, view(chunk(0, 0x40, {}))));
    CHECK(host.sent.size() == 2 && host.sent[1].second == Bytes({0x10, 2, 0, 0, 0, 0}));
    // A chunk that says more than its message, a middle chunk without a first. (Compressed chunks are decompressed by the session before
    // they get here: the set ignores the compression bits.)
    CHECK(!receive_chunk(set, 1005, view(chunk(2, 0x03, text("abc")))));
    host.reset();
    CHECK(!receive_chunk(set, 1005, view(chunk(3, 0x02, text("abc")))));
    host.reset();
  }
  {   // With everything: rdpdr, rdpsnd and drdynvc; sound clears INFO_NOAUDIOPLAYBACK, the microphone sets INFO_AUDIOCAPTURE.
    struct NullDevice final : hardware::IAudioDevice {
      const char* name() const override { return "null"; }
      bool initialize() override { return true; }
      void shutdown() override {}
      uint32_t write(ConstByteView pcm) override { return uint32_t(pcm.size()); }
      uint32_t queued_bytes() override { return 0; }
      uint32_t free_bytes() override { return 65536; }
      void set_volume(uint8_t) override {}
      uint8_t volume() const override { return 100; }
      void set_muted(bool) override {}
      bool muted() const override { return false; }
      hardware::AudioStatistics statistics() override { return {}; }
    } device;
    audio::AudioMixer mixer(device, a);
    CHECK(mixer.initialize());
    audio::AudioCaptureHub hub(a);
    CHECK(hub.initialize());
    env.mixer = &mixer;
    env.capture = &hub;
    settings.microphone = true;
    RdpChannelSet set(a, host, env, settings);
    CHECK(set.initialize());
    CHECK(set.static_count() == 3 && strcmp(set.static_name(0), "rdpdr") == 0 && strcmp(set.static_name(1), "rdpsnd") == 0 &&
          strcmp(set.static_name(2), "drdynvc") == 0);
    CHECK(set.info_flags(0x00080000u) == 0x00200000u);
    settings.microphone = false;
    env.mixer = nullptr;
    env.capture = nullptr;
  }
  CHECK(a.live == 0);
}

// --- display control --------------------------------------------------------------------------------------------------------------------

void test_display_control() {
  TestAllocator a;
  {
    FakeHost host(a);
    DisplayControl display(host);
    DynamicChannels dvc(a, host);
    CHECK(dvc.initialize() && dvc.add_listener(DisplayControl::kName, display));
    dvc.channel_joined(1005);
    CHECK(dvc.channel_message(view(caps_pdu(3))) && dvc.channel_message(view(create_pdu(4, DisplayControl::kName))));
    CHECK(!display.available() && !display.request(1000, 700, host.now));
    // DISPLAYCONTROL_CAPS_PDU: 2 monitors, each at most 2000 x 1000 (an area of 4,000,000 in all).
    Bytes caps;
    le32(caps, 5), le32(caps, 20), le32(caps, 2), le32(caps, 2000), le32(caps, 1000);
    CHECK(dvc.channel_message(view(data_pdu(3, 4, caps))));
    CHECK(display.available() && display.max_monitors() == 2 && display.max_area() == 4000000);
    // The limits: at least 200, at most 8192, an even width, within the area.
    uint32_t w = 101, h = 9000;
    display.clamp(&w, &h);
    CHECK(w == 200 && h == 8192);
    w = 3001, h = 2000;
    display.clamp(&w, &h);
    CHECK(w == 3000 && h == 1333);
    // A drag: sizes come and go; only the last, once settled for 500 ms, is sent; then nothing until the server reactivated.
    host.sent.clear();
    CHECK(display.request(900, 600, 1000));
    CHECK(display.poll(dvc, 1200, true, 1024, 768) && host.sent.empty());
    CHECK(display.request(1001, 700, 1300));
    CHECK(display.poll(dvc, 1700, true, 1024, 768) && host.sent.empty());
    CHECK(display.poll(dvc, 1800, true, 1024, 768) && host.sent.size() == 1);
    {
      const Bytes& p = host.sent[0].second;
      CHECK(p.size() == 58 && p[0] == 0x30 && p[1] == 4);
      const uint8_t* l = p.data() + 2;
      CHECK(get32(l) == 2 && get32(l + 4) == 56 && get32(l + 8) == 40 && get32(l + 12) == 1);
      CHECK(get32(l + 16) == 1 && get32(l + 20) == 0 && get32(l + 24) == 0 && get32(l + 28) == 1000 && get32(l + 32) == 700);
      CHECK(get32(l + 36) == 0 && get32(l + 40) == 0 && get32(l + 44) == 0 && get32(l + 48) == 100 && get32(l + 52) == 100);
    }
    CHECK(display.request(1200, 800, 1900));
    CHECK(display.poll(dvc, 2600, true, 1024, 768) && host.sent.size() == 1);   // (the first layout is still out)
    CHECK(display.poll(dvc, 2700, false, 1024, 768) && host.sent.size() == 1);  // the Deactivate All
    CHECK(display.poll(dvc, 2800, true, 1000, 700) && host.sent.size() == 2);   // reactivated: the next goes
    // A size the desktop has already is not sent; a server that keeps its size lets the next one go after a while.
    CHECK(display.poll(dvc, 2900, false, 1000, 700) && display.poll(dvc, 3000, true, 1200, 800));
    CHECK(display.request(1200, 800, 3000) && display.poll(dvc, 3600, true, 1200, 800) && host.sent.size() == 2);
    CHECK(display.request(640, 480, 3600) && display.poll(dvc, 4200, true, 1200, 800) && host.sent.size() == 3);
    CHECK(display.request(800, 600, 4300) && display.poll(dvc, 5000, true, 1200, 800) && host.sent.size() == 3);
    CHECK(display.poll(dvc, 9300, true, 1200, 800) && host.sent.size() == 4);
    // A caps PDU of the wrong length, or with a zero: protocol errors. Closing the channel ends it.
    Bytes bad = caps;
    bad[4] = 24;
    CHECK(!dvc.channel_message(view(data_pdu(3, 4, bad))));
    host.reset();
    CHECK(dvc.channel_message(view(Bytes{0x40, 4})) && !display.available());
    damage(caps, 200, 77, [&](const Bytes& m) {
      FakeHost h(a);
      DisplayControl dc(h);
      DynamicChannels d(a, h);
      if (!d.initialize() || !d.add_listener(DisplayControl::kName, dc)) return;
      d.channel_joined(1);
      (void)d.channel_message(view(caps_pdu(3)));
      (void)d.channel_message(view(create_pdu(4, DisplayControl::kName)));
      (void)d.channel_message(view(data_pdu(3, 4, m)));
      if (dc.request(5000, 5000, 0)) (void)dc.poll(d, 1000, true, 800, 600);
    });
  }
  CHECK(a.live == 0);
}

// --- sound ------------------------------------------------------------------------------------------------------------------------------

struct FakeAudioDevice final : hardware::IAudioDevice {
  uint64_t recorded = 0;
  const char* name() const override { return "fake"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t write(ConstByteView pcm) override {
    recorded += pcm.size();
    return uint32_t(pcm.size());
  }
  uint32_t queued_bytes() override { return 0; }
  uint32_t free_bytes() override { return 1 << 20; }
  void set_volume(uint8_t) override {}
  uint8_t volume() const override { return 100; }
  void set_muted(bool) override {}
  bool muted() const override { return false; }
  hardware::AudioStatistics statistics() override { return {}; }
};

void audio_format(Bytes& v, uint16_t tag, uint16_t channels, uint32_t rate, uint16_t block, uint16_t bits, const Bytes& extra = {}) {
  le16(v, tag), le16(v, channels), le32(v, rate), le32(v, rate * block), le16(v, block), le16(v, bits), le16(v, uint32_t(extra.size()));
  add(v, extra);
}
Bytes sound_pdu(uint8_t type, const Bytes& body, int body_size = -1) {
  Bytes m = {type, 0};
  le16(m, body_size < 0 ? uint32_t(body.size()) : uint32_t(body_size));
  add(m, body);
  return m;
}
Bytes server_formats(uint16_t version) {
  Bytes body;
  le32(body, 0), le32(body, 0), le32(body, 0), le16(body, 0);
  le16(body, 6);
  body.push_back(0);
  le16(body, version);
  body.push_back(0);
  audio_format(body, 0x0001, 2, 44100, 4, 16);                    // PCM 44.1 kHz stereo 16-bit
  audio_format(body, 0x0055, 2, 44100, 1, 0, {1, 0, 2, 0, 0, 0, 0x71, 0x05, 0, 0, 0, 0});   // MP3: not offered
  Bytes ima;
  le16(ima, 1017);
  audio_format(body, 0x0011, 1, 22050, 512, 4, ima);              // IMA ADPCM mono
  audio_format(body, 0x0006, 1, 8000, 1, 8);                      // A-law
  audio_format(body, 0x0001, 1, 22050, 1, 8);                     // PCM 8-bit mono
  audio_format(body, 0x0001, 6, 48000, 12, 16);                   // 5.1: not offered
  return sound_pdu(0x07, body);
}

void test_sound() {
  TestAllocator a;
  {
    FakeHost host(a);
    FakeAudioDevice device;
    audio::AudioMixer mixer(device, a);
    CHECK(mixer.initialize());
    RdpSound sound(a, host, mixer);
    sound.channel_joined(1006);
    CHECK(sound.channel_message(view(server_formats(8))));
    // Client Audio Formats and Version: ALIVE | VOLUME, full volume, no UDP port, the four formats it plays, version 8; then Quality Mode.
    CHECK(host.sent.size() == 2);
    {
      const Bytes& m = host.sent[0].second;
      CHECK(m[0] == 0x07 && get16(&m[2]) == m.size() - 4);
      const uint8_t* b = m.data() + 4;
      CHECK(get32(b) == 3 && get32(b + 4) == 0xFFFFFFFF && get32(b + 8) == 0 && get16(b + 12) == 0 && get16(b + 14) == 4 && b[16] == 0 &&
            get16(b + 17) == 8 && b[19] == 0);
      CHECK(get16(b + 20) == 0x0001 && get16(b + 22) == 2 && get32(b + 24) == 44100 && get16(b + 32) == 4 && get16(b + 34) == 16 && get16(b + 36) == 0);
      CHECK(get16(b + 38) == 0x0011 && get16(b + 54) == 2 && get16(b + 56) == 1017);
      CHECK(get16(b + 58) == 0x0006 && get16(b + 76) == 0x0001 && get16(b + 76 + 14) == 8);
      CHECK(m.size() == 4 + 20 + 18 + 20 + 18 + 18);
      CHECK(host.sent[1].second == Bytes({0x0C, 0, 4, 0, 2, 0, 0, 0}));
    }
    CHECK(sound.format_count() == 4 && sound.server_version() == 8);
    // Training: confirmed with its time stamp and size.
    host.sent.clear();
    Bytes training;
    le16(training, 0x1234), le16(training, 16);
    add(training, Bytes(12, 0x55));
    CHECK(sound.channel_message(view(sound_pdu(0x06, training))));
    CHECK(host.sent.size() == 1 && host.sent[0].second == Bytes({0x06, 0, 4, 0, 0x34, 0x12, 16, 0}));
    // Wave Info and Wave: 100 ms of PCM 44.1 kHz stereo (17,640 bytes), the first four in the Wave Info PDU.
    host.sent.clear();
    Bytes audio_data(17640);
    for (size_t i = 0; i < audio_data.size(); ++i) audio_data[i] = uint8_t(i * 7);
    Bytes info;
    le16(info, 1000), le16(info, 0);
    info.push_back(5);
    add(info, {0, 0, 0});
    add(info, Bytes(audio_data.begin(), audio_data.begin() + 4));
    CHECK(sound.channel_message(view(sound_pdu(0x02, info, int(12 + audio_data.size())))));
    CHECK(host.sent.empty());
    Bytes wave = {0, 0, 0, 0};
    wave.insert(wave.end(), audio_data.begin() + 4, audio_data.end());
    host.now += 20;   // (20 ms on the way)
    CHECK(sound.channel_message(view(wave)));
    CHECK(sound.waves_played() == 1 && sound.frames_written() == 4410 && mixer.stream_count() == 1);
    // SNDWAV_CONFIRM: the time stamp plus the 20 ms here, the 100 ms queued and the mixer's 50 ms; the block number.
    CHECK(host.sent.size() == 1);
    CHECK(host.sent.size() == 1 && host.sent[0].second[0] == 0x05 && get16(&host.sent[0].second[2]) == 4);
    if (host.sent.size() == 1) {
      const uint32_t stamp = get16(&host.sent[0].second[4]);
      CHECK(stamp == 1000 + 20 + 100 + 50);
      CHECK(host.sent[0].second[6] == 5);
    }
    // Wave2: IMA ADPCM, one block (1017 samples), and A-law; each in its own stream format.
    host.sent.clear();
    Bytes w2;
    le16(w2, 2000), le16(w2, 1);
    w2.push_back(6);
    add(w2, {0, 0, 0});
    le32(w2, 123456);
    Bytes block(512, 0x11);
    block[0] = 0, block[1] = 0, block[2] = 0, block[3] = 0;
    add(w2, block);
    CHECK(sound.channel_message(view(sound_pdu(0x0D, w2))));
    CHECK(host.sent.size() == 1 && host.sent[0].second[6] == 6 && sound.waves_played() == 2 && sound.frames_written() == 4410 + 1017);
    host.sent.clear();
    Bytes w3;
    le16(w3, 0xFFF0), le16(w3, 2);
    w3.push_back(7);
    add(w3, {0, 0, 0});
    le32(w3, 0);
    add(w3, Bytes(800, 0xD5));
    CHECK(sound.channel_message(view(sound_pdu(0x0D, w3))));
    CHECK(host.sent.size() == 1 && host.sent[0].second[6] == 7 && sound.frames_written() == 4410 + 1017 + 800);
    // (the time stamp wraps at 16 bits)
    CHECK(host.sent.size() == 1 && get16(&host.sent[0].second[4]) == ((0xFFF0 + 50 + 100) & 0xFFFF));
    // Volume (left full, right half), Pitch (ignored), a format that was not agreed, Close.
    Bytes volume;
    le32(volume, 0x8000FFFF);
    CHECK(sound.channel_message(view(sound_pdu(0x03, volume))) && sound.volume() == 0x8000FFFF);
    Bytes pitch;
    le32(pitch, 0x00010000);
    CHECK(sound.channel_message(view(sound_pdu(0x04, pitch))));
    Bytes w4 = w3;
    w4[2] = 9;
    CHECK(!sound.channel_message(view(sound_pdu(0x0D, w4))));
    host.reset();
    CHECK(sound.channel_message(view(sound_pdu(0x01, {}))));
    mixer.pump();
    // UDP sound was not offered.
    CHECK(!sound.channel_message(view(sound_pdu(0x0A, {1, 2, 3}))));
  }
  {   // The dynamic channel variant: the same PDUs, the answers on the dynamic channel.
    FakeHost host(a);
    FakeAudioDevice device;
    audio::AudioMixer mixer(device, a);
    CHECK(mixer.initialize());
    RdpSound sound(a, host, mixer);
    DynamicChannels dvc(a, host);
    CHECK(dvc.initialize() && dvc.add_listener(RdpSound::kDvcName, sound) && dvc.add_listener(RdpSound::kLossyDvcName, sound));
    dvc.channel_joined(1005);
    CHECK(dvc.channel_message(view(caps_pdu(3))) && dvc.channel_message(view(create_pdu(9, RdpSound::kDvcName))));
    host.sent.clear();
    const Bytes formats = server_formats(5);
    CHECK(dvc.channel_message(view(data_pdu(2, 9, Bytes(formats.begin(), formats.begin() + 50), uint32_t(formats.size())))));
    CHECK(dvc.channel_message(view(data_pdu(3, 9, Bytes(formats.begin() + 50, formats.end())))));
    CHECK(host.sent.size() == 1 && host.sent[0].first == 1005 && host.sent[0].second[0] == 0x30 && host.sent[0].second[1] == 9 && host.sent[0].second[2] == 0x07);
    CHECK(sound.format_count() == 4);   // (version 5: no Quality Mode PDU)
  }
  {   // Damage, every PDU.
    Bytes info;
    le16(info, 1), le16(info, 0);
    info.push_back(1);
    add(info, {0, 0, 0, 1, 2, 3, 4});
    Bytes w2;
    le16(w2, 2), le16(w2, 2);
    w2.push_back(3);
    add(w2, {0, 0, 0, 0, 0, 0, 0});
    add(w2, Bytes(64, 0xD5));
    Bytes w3;
    le16(w3, 2), le16(w3, 1);
    w3.push_back(3);
    add(w3, {0, 0, 0, 0, 0, 0, 0});
    add(w3, Bytes(512, 0x37));
    const std::vector<Bytes> pdus = {server_formats(8), sound_pdu(0x06, {1, 2, 8, 0, 9, 9, 9, 9}), sound_pdu(0x02, info, 12 + 40), sound_pdu(0x0D, w2),
                                     sound_pdu(0x0D, w3), sound_pdu(0x03, {1, 2, 3, 4})};
    uint64_t seed = 100;
    for (const Bytes& p : pdus)
      damage(p, 300, seed++, [&](const Bytes& m) {
        FakeHost host(a);
        FakeAudioDevice device;
        audio::AudioMixer mixer(device, a);
        if (!mixer.initialize()) return;
        RdpSound sound(a, host, mixer);
        sound.channel_joined(1);
        if (m.empty() || m[0] != 0x07) (void)sound.channel_message(view(server_formats(8)));
        (void)sound.channel_message(view(m));
        (void)sound.channel_message(view(Bytes(40, 0)));   // (a Wave PDU, if a Wave Info came)
      });
  }
  CHECK(a.live == 0);
}

// --- the microphone ---------------------------------------------------------------------------------------------------------------------

struct FakeInput final : hardware::IAudioCapture {
  std::vector<uint8_t> pending;
  const char* name() const override { return "fake input"; }
  uint32_t read(ByteView out) override {
    uint32_t n = uint32_t(std::min<size_t>(out.size(), pending.size()));
    n -= n % hardware::kAudioFrameSize;
    std::copy(pending.begin(), pending.begin() + n, out.data());
    pending.erase(pending.begin(), pending.begin() + n);
    return n;
  }
  uint32_t available_bytes() override { return uint32_t(pending.size()); }
  void flush() override { pending.clear(); }
  void set_gain(uint8_t) override {}
  uint8_t gain() const override { return 100; }
  void set_muted(bool) override {}
  bool muted() const override { return false; }
  hardware::AudioCaptureStatistics statistics() override { return {}; }
};

void test_audio_input() {
  TestAllocator a;
  {
    FakeHost host(a);
    FakeInput input;
    audio::AudioCaptureHub hub(a);
    CHECK(hub.initialize());
    hub.set_source(&input, SharedPointer<hardware::IAudioDevice>());
    RdpAudioInput mic(a, host, hub);
    DynamicChannels dvc(a, host);
    CHECK(dvc.initialize() && dvc.add_listener(RdpAudioInput::kName, mic));
    dvc.channel_joined(1005);
    CHECK(dvc.channel_message(view(caps_pdu(3))) && dvc.channel_message(view(create_pdu(6, RdpAudioInput::kName))));
    auto last = [&]() { return Bytes(host.sent.back().second.begin() + 2, host.sent.back().second.end()); };
    host.sent.clear();
    CHECK(dvc.channel_message(view(data_pdu(3, 6, {0x01, 0x01, 0, 0, 0}))));
    CHECK(last() == Bytes({0x01, 0x01, 0, 0, 0}));
    // MSG_SNDIN_FORMATS: PCM 44.1 kHz stereo and AAC; the answer has PCM only, with cbSizeFormatsPacket the whole PDU.
    Bytes formats = {0x02};
    le32(formats, 2), le32(formats, 0);
    audio_format(formats, 0x0001, 2, 44100, 4, 16);
    audio_format(formats, 0x00FF, 2, 44100, 1, 16, {0x12, 0x10});
    CHECK(dvc.channel_message(view(data_pdu(3, 6, formats))));
    {
      const Bytes m = last();
      CHECK(m.size() == 9 + 18 && m[0] == 0x02 && get32(&m[1]) == 1 && get32(&m[5]) == m.size() && get16(&m[9]) == 0x0001 && get32(&m[13]) == 44100);
    }
    CHECK(mic.format_count() == 1);
    // MSG_SNDIN_OPEN: 441 frames a packet, format 0. The answer: Format Change (0), then Open Reply (S_OK).
    host.sent.clear();
    Bytes open = {0x03};
    le32(open, 441), le32(open, 0);
    audio_format(open, 0x0001, 2, 44100, 4, 16);
    CHECK(dvc.channel_message(view(data_pdu(3, 6, open))));
    CHECK(host.sent.size() == 2);
    CHECK(host.sent.size() == 2 && Bytes(host.sent[0].second.begin() + 2, host.sent[0].second.end()) == Bytes({0x07, 0, 0, 0, 0}));
    CHECK(last() == Bytes({0x04, 0, 0, 0, 0}));
    CHECK(mic.recording());
    // Recorded sound: 100 ms at 48 kHz in, packets of 441 frames at 44.1 kHz out (Incoming Data, then Data).
    host.sent.clear();
    for (int i = 0; i < 4800; ++i) le16(input.pending, uint32_t(i * 13)), le16(input.pending, uint32_t(i * 13));
    for (int i = 0; i < 4; ++i) hub.pump();
    CHECK(mic.poll(host.now));
    CHECK(mic.packets_sent() >= 2);
    // Each packet: MSG_SNDIN_DATA_INCOMING alone, then MSG_SNDIN_DATA (1 + 441 * 4 bytes: a Data First PDU of 1600 and a Data PDU).
    {
      size_t i = 0, packets = 0;
      while (i < host.sent.size()) {
        CHECK(host.sent[i].second == Bytes({0x30, 6, 0x05}));
        CHECK(i + 2 < host.sent.size());
        if (i + 2 >= host.sent.size()) break;
        const Bytes& first = host.sent[i + 1].second;
        const Bytes& rest = host.sent[i + 2].second;
        CHECK(first.size() == 1600 && first[0] == 0x24 && first[1] == 6 && get16(&first[2]) == 1765 && first[4] == 0x06);
        CHECK(rest.size() == 2 + 1765 - 1596 && rest[0] == 0x30 && rest[1] == 6);
        i += 3, ++packets;
      }
      CHECK(packets == mic.packets_sent());
    }
    // A Format Change to a format that is not there: an error. Closing the channel stops recording.
    CHECK(!dvc.channel_message(view(data_pdu(3, 6, {0x07, 5, 0, 0, 0}))));
    host.reset();
    CHECK(dvc.channel_message(view(Bytes{0x40, 6})) && !mic.recording());
  }
  {
    Bytes formats = {0x02};
    le32(formats, 1), le32(formats, 0);
    audio_format(formats, 0x0001, 1, 16000, 2, 16);
    Bytes open = {0x03};
    le32(open, 160), le32(open, 0);
    audio_format(open, 0x0001, 1, 16000, 2, 16);
    uint64_t seed = 300;
    for (const Bytes& p : {formats, open, Bytes{0x01, 1, 0, 0, 0}, Bytes{0x07, 0, 0, 0, 0}})
      damage(p, 300, seed++, [&](const Bytes& m) {
        FakeHost host(a);
        audio::AudioCaptureHub hub(a);
        if (!hub.initialize()) return;
        RdpAudioInput mic(a, host, hub);
        DynamicChannels dvc(a, host);
        if (!dvc.initialize() || !dvc.add_listener(RdpAudioInput::kName, mic)) return;
        dvc.channel_joined(1);
        (void)dvc.channel_message(view(caps_pdu(3)));
        (void)dvc.channel_message(view(create_pdu(6, RdpAudioInput::kName)));
        if (m.empty() || m[0] != 0x02) (void)dvc.channel_message(view(data_pdu(3, 6, formats)));
        (void)dvc.channel_message(view(data_pdu(3, 6, m)));
        (void)mic.poll(0);
      });
  }
  CHECK(a.live == 0);
}

// --- device redirection -----------------------------------------------------------------------------------------------------------------

// A folder of this host as an IFileSystem (paths from the root are under `base`): what the drive works on.
class HostFileSystem final : public filesystem::IFileSystem {
 public:
  HostFileSystem(allocators::IAllocator& a, std::string base) : a_(a), base_(std::move(base)) {}
  std::string real(StringView path) const { return base_ + std::string(path.data(), path.size()); }

  filesystem::FileSystemInfo info() const override {
    filesystem::FileSystemInfo i;
    (void)i.type_name.assign("NTFS");
    struct statvfs s;
    if (statvfs(base_.c_str(), &s) == 0) i.total_bytes = uint64_t(s.f_blocks) * s.f_frsize, i.free_bytes = uint64_t(s.f_bavail) * s.f_frsize;
    return i;
  }
  static filesystem::Status from_errno(int e) {
    using filesystem::Status;
    switch (e) {
      case ENOENT: return Status::NotFound;
      case EEXIST: return Status::AlreadyExists;
      case ENOTDIR: return Status::NotADirectory;
      case EISDIR: return Status::IsADirectory;
      case ENOTEMPTY: return Status::NotEmpty;
      case EACCES:
      case EPERM: return Status::AccessDenied;
      case ENOSPC: return Status::NoSpace;
      default: return Status::IoError;
    }
  }
  class File final : public filesystem::IFile {
   public:
    explicit File(int fd) : fd_(fd) {}
    ~File() { ::close(fd_); }
    uint64_t size() const override {
      struct stat s;
      return fstat(fd_, &s) == 0 ? uint64_t(s.st_size) : 0;
    }
    filesystem::Status read(uint64_t offset, ByteView buffer, uint64_t* transferred) override {
      const ssize_t n = pread(fd_, buffer.data(), buffer.size(), off_t(offset));
      if (n < 0) return from_errno(errno);
      *transferred = uint64_t(n);
      return filesystem::Status::Ok;
    }
    filesystem::Status write(uint64_t offset, ConstByteView data, uint64_t* transferred) override {
      const ssize_t n = pwrite(fd_, data.data(), data.size(), off_t(offset));
      if (n < 0) return from_errno(errno);
      *transferred = uint64_t(n);
      return filesystem::Status::Ok;
    }
    filesystem::Status resize(uint64_t new_size) override { return ftruncate(fd_, off_t(new_size)) == 0 ? filesystem::Status::Ok : from_errno(errno); }
    filesystem::Status flush() override { return filesystem::Status::Ok; }

   private:
    int fd_;
  };
  class Directory final : public filesystem::IDirectory {
   public:
    Directory(DIR* d, std::string path) : d_(d), path_(std::move(path)) {}
    ~Directory() { closedir(d_); }
    filesystem::Status next(filesystem::DirectoryEntry* entry) override {
      for (;;) {
        dirent* e = readdir(d_);
        if (!e) return filesystem::Status::EndOfDirectory;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        return fill(path_ + "/" + e->d_name, e->d_name, entry);
      }
    }
    void rewind() override { rewinddir(d_); }

   private:
    DIR* d_;
    std::string path_;
  };
  static filesystem::Status fill(const std::string& path, const char* name, filesystem::DirectoryEntry* entry) {
    struct stat s;
    if (::stat(path.c_str(), &s) != 0) return from_errno(errno);
    *entry = filesystem::DirectoryEntry();
    (void)entry->name.assign(name);
    entry->type = S_ISDIR(s.st_mode) ? filesystem::NodeType::Directory : filesystem::NodeType::File;
    entry->size = S_ISDIR(s.st_mode) ? 0 : uint64_t(s.st_size);
    entry->read_only = !(s.st_mode & S_IWUSR);
    entry->modified = uint64_t(s.st_mtime);
    entry->created = uint64_t(s.st_mtime);
    entry->link_count = uint32_t(s.st_nlink);
    return filesystem::Status::Ok;
  }
  filesystem::Status open_file(StringView path, filesystem::OpenMode mode, UniquePointer<filesystem::IFile>* file) override {
    int flags = O_RDONLY;
    switch (mode) {
      case filesystem::OpenMode::Read: flags = O_RDONLY; break;
      case filesystem::OpenMode::ReadWrite: flags = O_RDWR; break;
      case filesystem::OpenMode::CreateOrOpen: flags = O_RDWR | O_CREAT; break;
      case filesystem::OpenMode::CreateTruncate: flags = O_RDWR | O_CREAT | O_TRUNC; break;
    }
    struct stat s;
    if (::stat(real(path).c_str(), &s) == 0 && S_ISDIR(s.st_mode)) return filesystem::Status::IsADirectory;
    const int fd = ::open(real(path).c_str(), flags, 0644);
    if (fd < 0) return from_errno(errno);
    *file = UniquePointer<filesystem::IFile>(UniquePointer<File>::make(a_, fd));
    return filesystem::Status::Ok;
  }
  filesystem::Status open_directory(StringView path, UniquePointer<filesystem::IDirectory>* directory) override {
    DIR* d = opendir(real(path).c_str());
    if (!d) return from_errno(errno);
    *directory = UniquePointer<filesystem::IDirectory>(UniquePointer<Directory>::make(a_, d, real(path)));
    return filesystem::Status::Ok;
  }
  filesystem::Status stat(StringView path, filesystem::DirectoryEntry* entry) override {
    const std::string p(path.data(), path.size());
    const size_t slash = p.rfind('/');
    return fill(real(path), slash == std::string::npos ? p.c_str() : p.c_str() + slash + 1, entry);
  }
  filesystem::Status create_directory(StringView path) override { return mkdir(real(path).c_str(), 0755) == 0 ? filesystem::Status::Ok : from_errno(errno); }
  filesystem::Status remove(StringView path) override {
    struct stat s;
    if (::stat(real(path).c_str(), &s) != 0) return from_errno(errno);
    const int r = S_ISDIR(s.st_mode) ? rmdir(real(path).c_str()) : unlink(real(path).c_str());
    return r == 0 ? filesystem::Status::Ok : from_errno(errno);
  }
  filesystem::Status rename(StringView from, StringView to) override {
    struct stat s;
    if (::stat(real(to).c_str(), &s) == 0) return filesystem::Status::AlreadyExists;
    return ::rename(real(from).c_str(), real(to).c_str()) == 0 ? filesystem::Status::Ok : from_errno(errno);
  }
  filesystem::Status flush() override { return filesystem::Status::Ok; }
  filesystem::Status set_metadata(StringView path, const filesystem::MetadataChange& change) override {
    struct stat s;
    if (::stat(real(path).c_str(), &s) != 0) return from_errno(errno);
    if (change.set_read_only && chmod(real(path).c_str(), change.read_only ? (s.st_mode & ~0222) : (s.st_mode | 0200)) != 0) return from_errno(errno);
    if (change.set_modified) {
      struct timespec t[2] = {{0, UTIME_OMIT}, {time_t(change.modified), 0}};
      if (utimensat(AT_FDCWD, real(path).c_str(), t, 0) != 0) return from_errno(errno);
    }
    return filesystem::Status::Ok;   // (no creation time on this host: set_created is the one part not kept)
  }

 private:
  allocators::IAllocator& a_;
  std::string base_;
};

struct FakePrinter final : hardware::IPrinter {
  hardware::PrinterInfo printer_info;
  std::vector<Bytes> jobs;
  bool full = false;
  FakePrinter() { printer_info.languages = 1u << uint8_t(hardware::PrinterLanguage::PostScript); }
  const char* name() const override { return "Office Laser"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  const hardware::PrinterInfo& info() const override { return printer_info; }
  hardware::PrinterState state() const override { return hardware::PrinterState::Ready; }
  bool submit(ConstByteView job, const char*) override {
    if (full) return false;
    jobs.push_back(bytes_of(job));
    return true;
  }
  void poll() override {}
  uint32_t pending_jobs() const override { return 0; }
  void cancel_all() override {}
  hardware::PrinterStatistics statistics() const override { return {}; }
};

struct Printers final : IRedirectedPrinters {
  SharedPointer<hardware::IPrinter> the_printer;
  uint32_t printer_count() override { return the_printer ? 1 : 0; }
  SharedPointer<hardware::IPrinter> printer(uint32_t index) override { return index == 0 ? the_printer : SharedPointer<hardware::IPrinter>(); }
};

struct Completion {
  uint32_t device = 0, completion = 0, status = 0xFFFFFFFF;
  Bytes body;
  bool valid = false;
};

struct DeviceRig {
  TestAllocator& a;
  FakeHost host;
  std::string base;
  HostFileSystem files;
  Printers printers;
  FakePrinter* printer = nullptr;
  UniquePointer<RdpDevices> devices;
  uint32_t next_completion = 1;

  DeviceRig(TestAllocator& alloc, const std::string& dir) : a(alloc), host(alloc), base(dir), files(alloc, dir) {
    SharedPointer<FakePrinter> p = SharedPointer<FakePrinter>::make(a);
    printer = p.get();
    printers.the_printer = SharedPointer<hardware::IPrinter>(p);
    mkdir((dir + "/Desktop").c_str(), 0755);
    devices = UniquePointer<RdpDevices>::make(a, a, host, &files, StringView("/Desktop"), &printers, StringView("PC-7"));
  }
  // The drive on `other` (no printers).
  DeviceRig(TestAllocator& alloc, const std::string& dir, filesystem::IFileSystem& other) : a(alloc), host(alloc), base(dir), files(alloc, dir) {
    devices = UniquePointer<RdpDevices>::make(a, a, host, &other, StringView("/Desktop"), nullptr, StringView("PC-7"));
  }
  ~DeviceRig() { devices = UniquePointer<RdpDevices>(); }
  bool message(const Bytes& m) { return devices->channel_message(view(m)); }
  static Bytes core(uint16_t packet, const Bytes& body) {
    Bytes m;
    le16(m, 0x4472), le16(m, packet);
    add(m, body);
    return m;
  }
  // The announce sequence up to the device list.
  void start() {
    Bytes announce;
    le16(announce, 1), le16(announce, 0x000D), le32(announce, 0x2A);
    CHECK(message(core(0x496E, announce)));
    Bytes caps;
    le16(caps, 1), le16(caps, 0);
    le16(caps, 1), le16(caps, 44), le32(caps, 2), add(caps, Bytes(36, 0));
    CHECK(message(core(0x5350, caps)));
    Bytes confirm;
    le16(confirm, 1), le16(confirm, 0x000C), le32(confirm, 0x2A);
    CHECK(message(core(0x4343, confirm)));
    CHECK(message(core(0x554C, {})));
    Bytes reply;
    le32(reply, 1), le32(reply, 0);
    CHECK(message(core(0x6472, reply)));
    Bytes reply2;
    le32(reply2, 2), le32(reply2, 0);
    CHECK(message(core(0x6472, reply2)));
  }
  // One I/O request; the completion it got (if one came).
  Completion irp(uint32_t device, uint32_t file, uint32_t major, uint32_t minor, const Bytes& body, bool expect_reply = true) {
    const size_t before = host.sent.size();
    Bytes m;
    le32(m, device), le32(m, file), le32(m, next_completion), le32(m, major), le32(m, minor);
    add(m, body);
    const uint32_t id = next_completion++;
    CHECK(message(core(0x4952, m)));
    Completion c;
    if (host.sent.size() == before) {
      CHECK(!expect_reply);
      return c;
    }
    CHECK(expect_reply);
    return parse(host.sent.back().second, id);
  }
  static Completion parse(const Bytes& p, uint32_t id) {
    Completion c;
    if (p.size() < 16 || get16(&p[0]) != 0x4472 || get16(&p[2]) != 0x4943) return c;
    c.device = get32(&p[4]);
    c.completion = get32(&p[8]);
    c.status = get32(&p[12]);
    c.body.assign(p.begin() + 16, p.end());
    c.valid = c.completion == id || id == 0;
    return c;
  }
  Completion create(const std::string& path, uint32_t access, uint32_t disposition, uint32_t options = 0, uint32_t share = 7, uint32_t attributes = 0) {
    Bytes b;
    const Bytes name = utf16(path, true);
    le32(b, access), le64(b, 0), le32(b, attributes), le32(b, share), le32(b, disposition), le32(b, options), le32(b, uint32_t(name.size()));
    add(b, name);
    return irp(1, 0, 0, 0, b);
  }
  static uint32_t file_of(const Completion& c) { return c.body.size() >= 4 ? get32(c.body.data()) : 0; }
  Completion read(uint32_t file, uint32_t length, uint64_t offset) {
    Bytes b;
    le32(b, length), le64(b, offset), add(b, Bytes(20, 0));
    return irp(1, file, 3, 0, b);
  }
  Completion write(uint32_t file, const Bytes& data, uint64_t offset) {
    Bytes b;
    le32(b, uint32_t(data.size())), le64(b, offset), add(b, Bytes(20, 0)), add(b, data);
    return irp(1, file, 4, 0, b);
  }
  Completion query(uint32_t major, uint32_t file, uint32_t klass) {
    Bytes b;
    le32(b, klass), le32(b, 0), add(b, Bytes(24, 0));
    return irp(1, file, major, 0, b);
  }
  Completion set(uint32_t file, uint32_t klass, const Bytes& buffer) {
    Bytes b;
    le32(b, klass), le32(b, uint32_t(buffer.size())), add(b, Bytes(24, 0)), add(b, buffer);
    return irp(1, file, 6, 0, b);
  }
  Completion directory(uint32_t file, uint32_t klass, bool initial, const std::string& pattern) {
    Bytes b;
    const Bytes name = initial ? utf16(pattern, true) : Bytes();
    le32(b, klass), b.push_back(initial ? 1 : 0), le32(b, uint32_t(name.size())), add(b, Bytes(23, 0)), add(b, name);
    return irp(1, file, 0x0C, 1, b);
  }
  Completion control(uint32_t file, uint32_t code, const Bytes& input, uint32_t output_length = 1024) {
    Bytes b;
    le32(b, output_length), le32(b, uint32_t(input.size())), le32(b, code), add(b, Bytes(20, 0)), add(b, input);
    return irp(1, file, 0x0E, 0, b);
  }
  Completion lock(uint32_t file, uint32_t operation, bool wait, uint64_t offset, uint64_t length, bool expect_reply = true) {
    Bytes b;
    le32(b, operation), le32(b, wait ? 1 : 0), le32(b, 1), add(b, Bytes(20, 0)), le64(b, length), le64(b, offset);
    return irp(1, file, 0x11, 0, b, expect_reply);
  }
  Completion close(uint32_t file) { return irp(1, file, 2, 0, Bytes(32, 0)); }
  std::string host_file(const std::string& path) {
    FILE* f = fopen((base + "/Desktop" + path).c_str(), "rb");
    if (!f) return "<missing>";
    std::string s;
    int c;
    while ((c = fgetc(f)) != EOF) s += char(c);
    fclose(f);
    return s;
  }
};

constexpr uint32_t kGenericRead = 0x80000000, kGenericWrite = 0x40000000, kDelete = 0x00010000, kReadAttributes = 0x80, kWriteAttributes = 0x100;

// The names a directory query gives, one request at a time, until STATUS_NO_MORE_FILES.
std::vector<std::string> list(DeviceRig& rig, uint32_t file, uint32_t klass, const std::string& pattern, uint32_t* first_status = nullptr) {
  std::vector<std::string> names;
  for (int i = 0; i < 100; ++i) {
    const Completion c = rig.directory(file, klass, i == 0, pattern);
    if (i == 0 && first_status) *first_status = c.status;
    if (c.status != 0) {
      CHECK(c.body.size() == 5 && get32(c.body.data()) == 0);
      break;
    }
    const uint32_t length = get32(c.body.data());
    CHECK(length == c.body.size() - 4);
    const uint8_t* e = c.body.data() + 4;
    CHECK(get32(e) == 0);   // NextEntryOffset: one entry
    size_t name_at = 0;
    uint32_t name_length = 0;
    switch (klass) {
      case 1: name_at = 64, name_length = get32(e + 60); break;
      case 2: name_at = 68, name_length = get32(e + 60); break;
      case 3:
        name_at = 94, name_length = get32(e + 60);
        {
          // ShortNameLength: none for a name that is 8.3 already (and for "." and ".."), an 8.3 name for any other.
          const std::string long_name = from_utf16(e + name_at, name_length);
          const bool plain = long_name == "." || long_name == ".." || network::remote::rdp::is_short_name(StringView(long_name.data(), long_name.size()));
          CHECK(e[68] <= 24 && e[68] % 2 == 0 && (e[68] == 0) == plain);
          if (e[68]) {
            const std::string short_name = from_utf16(e + 70, e[68]);
            CHECK(network::remote::rdp::is_short_name(StringView(short_name.data(), short_name.size())) && short_name.find('~') != std::string::npos);
          }
        }
        break;
      case 12: name_at = 12, name_length = get32(e + 8); break;
    }
    CHECK(name_at + name_length == length);
    names.push_back(from_utf16(e + name_at, name_length));
  }
  std::sort(names.begin(), names.end());
  return names;
}

void test_devices(const std::string& tmp) {
  TestAllocator a;
  {
    DeviceRig rig(a, tmp);
    CHECK(rig.devices->initialize());
    rig.devices->channel_joined(1004);
    CHECK(rig.devices->has_devices() && rig.devices->printer_count() == 1);
    rig.start();
    // The answers to the announce: Client Announce Reply (version 1.12, the server's id), Client Name, Client Core Capability, Device List.
    auto& sent = rig.host.sent;
    CHECK(sent.size() == 4);
    if (sent.size() == 4) {
      CHECK(sent[0].second == DeviceRig::core(0x4343, {1, 0, 0x0C, 0, 0x2A, 0, 0, 0}));
      {
        const Bytes& m = sent[1].second;
        CHECK(get16(&m[2]) == 0x434E && get32(&m[4]) == 1 && get32(&m[8]) == 0 && get32(&m[12]) == 10 && from_utf16(&m[16], 10) == "PC-7");
      }
      {
        const Bytes& m = sent[2].second;
        CHECK(get16(&m[2]) == 0x4350 && get16(&m[4]) == 3);
        const uint8_t* g = &m[8];
        CHECK(get16(g) == 1 && get16(g + 2) == 44 && get32(g + 4) == 2 && get16(g + 16) == 1 && get16(g + 18) == 0x0C && get32(g + 20) == 0xFFFF &&
              get32(g + 28) == 5 && get32(g + 32) == 1 && get32(g + 40) == 0);
        CHECK(get16(g + 44) == 2 && get16(g + 46) == 8 && get32(g + 48) == 1);
        CHECK(get16(g + 52) == 4 && get16(g + 54) == 8 && get32(g + 56) == 2);
        CHECK(m.size() == 8 + 44 + 8 + 8);
      }
      {
        const Bytes& m = sent[3].second;
        CHECK(get16(&m[2]) == 0x4441 && get32(&m[4]) == 2);
        const uint8_t* d = &m[8];
        CHECK(get32(d) == 8 && get32(d + 4) == 1 && std::string(reinterpret_cast<const char*>(d + 8), 8) == std::string("DESKTOP\0", 8) && get32(d + 16) == 0);
        const uint8_t* p = d + 20;
        CHECK(get32(p) == 4 && get32(p + 4) == 2 && std::string(reinterpret_cast<const char*>(p + 8), 4) == "PRN1");
        const uint32_t data_length = get32(p + 16);
        const uint8_t* pd = p + 20;
        const uint32_t driver_length = get32(pd + 12), name_length = get32(pd + 16);
        CHECK(get32(pd) == 2 /* default */ && get32(pd + 8) == 0 && get32(pd + 20) == 0 && data_length == 24 + driver_length + name_length);
        CHECK(from_utf16(pd + 24, driver_length) == "Microsoft PS Class Driver" && from_utf16(pd + 24 + driver_length, name_length) == "Office Laser");
        CHECK(m.size() == size_t(p + 20 + data_length - m.data()));
      }
    }
    // --- create, write, read
    const uint32_t rw = kGenericRead | kGenericWrite | kDelete;
    Completion c = rig.create("\\notes.txt", rw, 2 /* FILE_CREATE */, 0x40, 0 /* no sharing */);
    CHECK(c.status == 0 && c.body.size() == 5 && c.body[4] == 2 /* FILE_CREATED */);
    const uint32_t notes = DeviceRig::file_of(c);
    c = rig.write(notes, text("hello world"), 0);
    CHECK(c.status == 0 && c.body == Bytes({11, 0, 0, 0, 0}));
    c = rig.read(notes, 5, 6);
    CHECK(c.status == 0 && c.body == Bytes({5, 0, 0, 0, 'w', 'o', 'r', 'l', 'd'}));
    c = rig.read(notes, 5, 100);
    CHECK(c.status == ntstatus::kEndOfFile && c.body == Bytes({0, 0, 0, 0}));
    CHECK(rig.host_file("/notes.txt") == "hello world");
    // The sharing mode: no one else may open it; FILE_CREATE of a name that is there.
    CHECK(rig.create("\\notes.txt", kGenericRead, 1).status == ntstatus::kSharingViolation);
    CHECK(rig.create("\\NOTES.TXT", kReadAttributes, 2).status == ntstatus::kObjectNameCollision);
    // --- query information
    c = rig.query(5, notes, 4);   // FileBasicInformation
    CHECK(c.status == 0 && c.body.size() == 4 + 36 && get32(c.body.data()) == 36);
    if (c.body.size() == 40) CHECK(get64(&c.body[4 + 16]) > 116444736000000000ull && get32(&c.body[4 + 32]) == 0x20);
    c = rig.query(5, notes, 5);   // FileStandardInformation
    CHECK(c.status == 0 && c.body.size() == 4 + 22 && get32(c.body.data()) == 22);
    if (c.body.size() == 26) CHECK(get64(&c.body[4]) == 4096 && get64(&c.body[12]) == 11 && get32(&c.body[20]) == 1 && c.body[24] == 0 && c.body[25] == 0);
    c = rig.query(5, notes, 35);  // FileAttributeTagInformation
    CHECK(c.status == 0 && c.body == Bytes({8, 0, 0, 0, 0x20, 0, 0, 0, 0, 0, 0, 0}));
    CHECK(rig.query(5, notes, 18).status == ntstatus::kInvalidInfoClass);
    // --- query volume information
    c = rig.query(0x0A, notes, 1);   // FileFsVolumeInformation
    CHECK(c.status == 0 && get32(c.body.data()) == 18 + 14 && c.body.size() == 4 + 18 + 14);
    if (c.body.size() == 36) CHECK(get32(&c.body[4 + 12]) == 14 && from_utf16(&c.body[4 + 18], 14) == "Desktop");
    c = rig.query(0x0A, notes, 3);   // FileFsSizeInformation
    CHECK(c.status == 0 && c.body.size() == 4 + 24 && get32(&c.body[4 + 16]) == 8 && get32(&c.body[4 + 20]) == 512);
    c = rig.query(0x0A, notes, 7);   // FileFsFullSizeInformation
    CHECK(c.status == 0 && c.body.size() == 4 + 32 && get64(&c.body[4 + 8]) == get64(&c.body[4 + 16]));
    c = rig.query(0x0A, notes, 4);   // FileFsDeviceInformation
    CHECK(c.status == 0 && c.body == Bytes({8, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0}));
    c = rig.query(0x0A, notes, 5);   // FileFsAttributeInformation
    CHECK(c.status == 0 && c.body.size() == 4 + 12 + 8 && get32(&c.body[4 + 4]) == 255 && get32(&c.body[4 + 8]) == 8 && from_utf16(&c.body[16], 8) == "NTFS");
    CHECK(rig.query(0x0B, notes, 2).status == ntstatus::kNotSupported);
    // --- set information: the end of file, the allocation, the basic times and read-only
    Bytes eof;
    le64(eof, 5);
    c = rig.set(notes, 20, eof);
    CHECK(c.status == 0 && c.body == Bytes({8, 0, 0, 0}));
    CHECK(rig.host_file("/notes.txt") == "hello");
    le64(eof, 3), eof.erase(eof.begin(), eof.begin() + 8);
    CHECK(rig.set(notes, 19, eof).status == 0 && rig.host_file("/notes.txt") == "hel");
    {
      Bytes basic;
      const uint64_t when = (1700000000ull + 11644473600ull) * 10000000ull;
      le64(basic, 0), le64(basic, 0), le64(basic, when), le64(basic, 0), le32(basic, 0);
      CHECK(rig.set(notes, 4, basic).status == 0);
      struct stat s;
      CHECK(::stat((tmp + "/Desktop/notes.txt").c_str(), &s) == 0 && s.st_mtime == 1700000000);
      Bytes hidden;
      le64(hidden, 0), le64(hidden, 0), le64(hidden, 0), le64(hidden, 0), le32(hidden, 0x02);
      CHECK(rig.set(notes, 4, hidden).status == ntstatus::kNotSupported);
    }
    // --- folders, and names found without regard to case
    c = rig.create("\\Sub", kGenericRead, 2, 0x01);
    CHECK(c.status == 0 && c.body[4] == 2);
    const uint32_t sub = DeviceRig::file_of(c);
    c = rig.create("\\sub\\Inner.TXT", kGenericWrite, 5 /* FILE_OVERWRITE_IF */, 0x40);
    CHECK(c.status == 0 && c.body[4] == 2 && rig.host_file("/Sub/Inner.TXT") == "");
    const uint32_t inner = DeviceRig::file_of(c);
    CHECK(rig.write(inner, text("x"), 0).status == 0);
    CHECK(rig.close(inner).status == 0 && rig.close(inner).status == ntstatus::kInvalidHandle);
    c = rig.create("\\SUB\\inner.txt", kGenericWrite, 5, 0x40);
    CHECK(c.status == 0 && c.body[4] == 3 /* FILE_OVERWRITTEN */ && rig.host_file("/Sub/Inner.TXT") == "");
    CHECK(rig.close(DeviceRig::file_of(c)).body == Bytes(5, 0));
    CHECK(rig.create("\\missing.txt", kGenericRead, 1).status == ntstatus::kObjectNameNotFound);
    CHECK(rig.create("\\no\\such\\file", kGenericRead, 1).status == ntstatus::kObjectPathNotFound);
    CHECK(rig.create("\\..\\etc\\passwd", kGenericRead, 1).status == ntstatus::kObjectNameInvalid);
    CHECK(rig.create("\\a|b", kGenericRead, 3).status == ntstatus::kObjectNameInvalid);
    CHECK(rig.create("\\Sub", kGenericRead, 1, 0x40).status == ntstatus::kFileIsADirectory);
    CHECK(rig.create("\\notes.txt", kGenericRead, 1, 0x01).status == ntstatus::kNotADirectory);   // (the type is checked before the sharing)
    // --- directory queries: every class, the patterns, ".", ".." (not at the root)
    c = rig.create("\\", kGenericRead, 1, 0x01);
    CHECK(c.status == 0);
    const uint32_t root = DeviceRig::file_of(c);
    CHECK(list(rig, root, 3, "\\*") == std::vector<std::string>({"Sub", "notes.txt"}));
    CHECK(list(rig, root, 1, "\\*.TXT") == std::vector<std::string>({"notes.txt"}));
    CHECK(list(rig, root, 2, "\\?ub") == std::vector<std::string>({"Sub"}));
    CHECK(list(rig, sub, 12, "\\Sub\\*") == std::vector<std::string>({".", "..", "Inner.TXT"}));
    CHECK(list(rig, sub, 12, "\\Sub\\<.txt") == std::vector<std::string>({"Inner.TXT"}));
    uint32_t first = 0;
    CHECK(list(rig, root, 3, "\\nothing*", &first).empty() && first == ntstatus::kNoSuchFile);
    CHECK(rig.directory(root, 37, true, "\\*").status == ntstatus::kInvalidInfoClass);
    CHECK(rig.directory(notes, 3, true, "\\*").status == ntstatus::kInvalidParameter);
    // --- device control
    c = rig.control(notes, 0x000900A8, {});   // FSCTL_GET_REPARSE_POINT
    CHECK(c.status == ntstatus::kNotAReparsePoint && c.body == Bytes({0, 0, 0, 0}));
    c = rig.control(notes, 0x00090028, {});   // FSCTL_IS_VOLUME_MOUNTED
    CHECK(c.status == 0 && c.body == Bytes({0, 0, 0, 0}));
    c = rig.control(notes, 0x0009003C, {});   // FSCTL_GET_COMPRESSION
    CHECK(c.status == 0 && c.body == Bytes({2, 0, 0, 0, 0, 0}));
    {
      Bytes range;
      le64(range, 1), le64(range, 100);
      c = rig.control(notes, 0x000940CF, range);   // FSCTL_QUERY_ALLOCATED_RANGES: the file is 3 bytes
      CHECK(c.status == 0 && c.body.size() == 4 + 16 && get64(&c.body[4]) == 1 && get64(&c.body[12]) == 2);
    }
    c = rig.control(notes, 0x00090018, {});   // FSCTL_LOCK_VOLUME: not here
    CHECK(c.status == ntstatus::kInvalidDeviceRequest && c.body == Bytes({0, 0, 0, 0}));
    // --- rename (with and without replacing), delete on close
    {
      Bytes rename = {0, 0};
      const Bytes name = utf16("\\Sub\\moved.txt");
      le32(rename, uint32_t(name.size()));
      add(rename, name);
      c = rig.set(notes, 10, rename);
      CHECK(c.status == 0 && get32(c.body.data()) == rename.size());
      CHECK(rig.host_file("/Sub/moved.txt") == "hel" && rig.host_file("/notes.txt") == "<missing>");
      CHECK(rig.read(notes, 3, 0).body == Bytes({3, 0, 0, 0, 'h', 'e', 'l'}));   // (the handle follows the file)
      Bytes onto = {0, 0};
      const Bytes inner_name = utf16("\\Sub\\Inner.TXT");
      le32(onto, uint32_t(inner_name.size()));
      add(onto, inner_name);
      CHECK(rig.set(notes, 10, onto).status == ntstatus::kObjectNameCollision);
      onto[0] = 1;   // ReplaceIfExists
      CHECK(rig.set(notes, 10, onto).status == 0 && rig.host_file("/Sub/Inner.TXT") == "hel");
      // The disposition: deleted when the last handle closes.
      CHECK(rig.set(notes, 13, {1}).status == 0);
      c = rig.query(5, notes, 5);
      CHECK(c.body.size() == 26 && c.body[24] == 1);
      CHECK(rig.close(notes).status == 0 && rig.host_file("/Sub/Inner.TXT") == "<missing>");
      // A folder that is not empty cannot be deleted.
      FILE* f = fopen((tmp + "/Desktop/Sub/keep").c_str(), "w");
      if (f) fclose(f);
      c = rig.create("\\Sub", kDelete | kReadAttributes, 1, 0x01);
      CHECK(rig.set(DeviceRig::file_of(c), 13, {1}).status == ntstatus::kDirectoryNotEmpty);
      CHECK(rig.close(DeviceRig::file_of(c)).status == 0);
    }
    // --- byte-range locks between two handles
    {
      const uint32_t x = DeviceRig::file_of(rig.create("\\lock.bin", kGenericRead | kGenericWrite, 5, 0x40, 3));
      const uint32_t y = DeviceRig::file_of(rig.create("\\lock.bin", kGenericRead | kGenericWrite, 1, 0x40, 3));
      CHECK(x && y && rig.write(x, Bytes(100, 7), 0).status == 0);
      CHECK(rig.lock(x, 3, false, 0, 10).status == 0);
      CHECK(rig.lock(y, 2, false, 5, 5).status == ntstatus::kLockNotGranted);
      CHECK(rig.read(y, 4, 0).status == ntstatus::kFileLockConflict);
      CHECK(rig.read(x, 4, 0).status == 0);
      CHECK(rig.write(y, Bytes(1, 1), 50).status == 0);
      const uint32_t waiting = rig.next_completion;
      rig.lock(y, 2, true, 5, 5, false);   // (pending)
      CHECK(rig.lock(x, 4, false, 0, 9).status == ntstatus::kRangeNotLocked);
      // The unlock is answered, then the lock that waited for it is granted (DR_DRIVE_LOCK_RSP: the reply and 5 bytes of padding).
      const size_t before = rig.host.sent.size();
      const uint32_t unlock = rig.next_completion;
      (void)rig.lock(x, 4, false, 0, 10);
      CHECK(rig.host.sent.size() == before + 2);
      if (rig.host.sent.size() == before + 2) {
        const Completion unlocked = DeviceRig::parse(rig.host.sent[before].second, unlock);
        CHECK(unlocked.valid && unlocked.status == 0 && unlocked.body == Bytes(5, 0));
        const Completion granted = DeviceRig::parse(rig.host.sent[before + 1].second, waiting);
        CHECK(granted.valid && granted.status == 0 && granted.body == Bytes(5, 0));
      }
      CHECK(rig.write(x, Bytes(1, 1), 6).status == ntstatus::kFileLockConflict);   // (a shared lock: nobody writes)
      CHECK(rig.close(y).status == 0 && rig.write(x, Bytes(1, 1), 6).status == 0);
      CHECK(rig.close(x).status == 0);
    }
    // --- change notifications
    {
      Bytes notify = {0};
      le32(notify, 0x01 | 0x02 | 0x08 | 0x10);
      add(notify, Bytes(27, 0));
      const uint32_t id = rig.next_completion;
      CHECK(!rig.irp(1, root, 0x0C, 2, notify, false).valid);
      CHECK(rig.devices->drive()->watching());
      rig.host.sent.clear();
      CHECK(rig.devices->poll(5000) && rig.host.sent.empty());   // (nothing changed)
      FILE* f = fopen((tmp + "/Desktop/new.txt").c_str(), "w");
      if (f) fclose(f);
      CHECK(rig.devices->poll(7000) && rig.host.sent.size() == 1);
      if (rig.host.sent.size() == 1) {
        const Completion n = DeviceRig::parse(rig.host.sent[0].second, id);
        CHECK(n.valid && n.status == 0);
        const uint32_t length = get32(n.body.data());
        CHECK(length == 12 + 14 && n.body.size() == 4 + length);
        if (n.body.size() == 4 + 26) CHECK(get32(&n.body[4]) == 0 && get32(&n.body[8]) == 1 && get32(&n.body[12]) == 14 && from_utf16(&n.body[16], 14) == "new.txt");
      }
      // Another waits; the handle closes: STATUS_NOTIFY_CLEANUP.
      const uint32_t id2 = rig.next_completion;
      CHECK(!rig.irp(1, root, 0x0C, 2, notify, false).valid);
      rig.host.sent.clear();
      CHECK(rig.close(root).status == 0);
      CHECK(rig.host.sent.size() == 2);
      if (rig.host.sent.size() == 2) {
        const Completion cleanup = DeviceRig::parse(rig.host.sent[0].second, id2);
        CHECK(cleanup.valid && cleanup.status == ntstatus::kNotifyCleanup);
      }
    }
    CHECK(rig.close(sub).status == 0);
    CHECK(rig.irp(1, 999, 3, 0, Bytes(32, 0)).status == ntstatus::kInvalidHandle);
    CHECK(rig.devices->drive()->open_handles() == 0);
    // --- a print job: create, two writes, close: one job for the printer
    {
      Bytes create;
      le32(create, 0x40000000), le64(create, 0), le32(create, 0), le32(create, 0), le32(create, 2), le32(create, 0), le32(create, 0);
      Completion job = rig.irp(2, 0, 0, 0, create);
      CHECK(job.status == 0 && job.device == 2);
      const uint32_t file = DeviceRig::file_of(job);
      Bytes w;
      le32(w, 6), le64(w, 0), add(w, Bytes(20, 0)), add(w, text("%!PS\n%"));
      CHECK(rig.irp(2, file, 4, 0, w).body == Bytes({6, 0, 0, 0, 0}));
      Bytes w2;
      le32(w2, 4), le64(w2, 6), add(w2, Bytes(20, 0)), add(w2, text("%EOF"));
      CHECK(rig.irp(2, file, 4, 0, w2).status == 0);
      CHECK(rig.irp(2, file, 2, 0, Bytes(32, 0)).status == 0);
      CHECK(rig.printer->jobs.size() == 1 && rig.printer->jobs[0] == text("%!PS\n%%EOF") && rig.devices->jobs_submitted() == 1);
      rig.printer->full = true;
      job = rig.irp(2, 0, 0, 0, create);
      CHECK(rig.irp(2, DeviceRig::file_of(job), 4, 0, w).status == 0);
      CHECK(rig.irp(2, DeviceRig::file_of(job), 2, 0, Bytes(32, 0)).status == ntstatus::kPrintQueueFull);
      CHECK(rig.irp(2, 0, 3, 0, Bytes(32, 0)).status == ntstatus::kInvalidDeviceRequest);
    }
    CHECK(rig.irp(77, 0, 0, 0, Bytes(40, 0)).status == 0xC000000E);   // STATUS_NO_SUCH_DEVICE
  }
  {   // Damage: the announce sequence and every request kind, cut short and with bits flipped.
    std::vector<Bytes> requests;
    auto req = [&](uint32_t file, uint32_t major, uint32_t minor, const Bytes& body) {
      Bytes m;
      le32(m, 1), le32(m, file), le32(m, 9), le32(m, major), le32(m, minor);
      add(m, body);
      requests.push_back(DeviceRig::core(0x4952, m));
    };
    {
      Bytes b;
      const Bytes name = utf16("\\fuzz.txt", true);
      le32(b, kGenericRead | kGenericWrite | kDelete), le64(b, 0), le32(b, 0), le32(b, 7), le32(b, 3), le32(b, 0x40), le32(b, uint32_t(name.size()));
      add(b, name);
      req(0, 0, 0, b);
      Bytes w;
      le32(w, 3), le64(w, 0), add(w, Bytes(20, 0)), add(w, text("abc"));
      req(1, 4, 0, w);
      Bytes r;
      le32(r, 3), le64(r, 0), add(r, Bytes(20, 0));
      req(1, 3, 0, r);
      for (uint32_t klass : {4u, 5u, 35u}) {
        Bytes q;
        le32(q, klass), le32(q, 0), add(q, Bytes(24, 0));
        req(1, 5, 0, q);
      }
      for (uint32_t klass : {1u, 3u, 4u, 5u, 7u}) {
        Bytes q;
        le32(q, klass), le32(q, 0), add(q, Bytes(24, 0));
        req(1, 0x0A, 0, q);
      }
      Bytes rename = {1, 0};
      const Bytes to = utf16("\\fuzz2.txt");
      le32(rename, uint32_t(to.size())), add(rename, to);
      for (const auto& [klass, buffer] : std::vector<std::pair<uint32_t, Bytes>>{{20, Bytes(8, 1)}, {13, Bytes{1}}, {10, rename}, {4, Bytes(36, 0)}}) {
        Bytes s;
        le32(s, klass), le32(s, uint32_t(buffer.size())), add(s, Bytes(24, 0)), add(s, buffer);
        req(1, 6, 0, s);
      }
      Bytes d;
      const Bytes pattern = utf16("\\*", true);
      le32(d, 3), d.push_back(1), le32(d, uint32_t(pattern.size())), add(d, Bytes(23, 0)), add(d, pattern);
      req(2, 0x0C, 1, d);
      Bytes n = {1};
      le32(n, 0x1F), add(n, Bytes(27, 0));
      req(2, 0x0C, 2, n);
      Bytes c;
      Bytes range;
      le64(range, 0), le64(range, 10);
      le32(c, 64), le32(c, 16), le32(c, 0x000940CF), add(c, Bytes(20, 0)), add(c, range);
      req(1, 0x0E, 0, c);
      Bytes l;
      le32(l, 3), le32(l, 0), le32(l, 1), add(l, Bytes(20, 0)), le64(l, 10), le64(l, 0);
      req(1, 0x11, 0, l);
    }
    Bytes announce;
    le16(announce, 1), le16(announce, 0x000D), le32(announce, 0x2A);
    requests.push_back(DeviceRig::core(0x496E, announce));
    uint64_t seed = 500;
    for (const Bytes& r : requests)
      damage(r, 120, seed++, [&](const Bytes& m) {
        DeviceRig rig(a, tmp);
        if (!rig.devices->initialize()) return;
        rig.devices->channel_joined(1004);
        // An open file (id 1) and the root (id 2), then the damaged message.
        (void)rig.create("\\fuzz.txt", kGenericRead | kGenericWrite | kDelete, 3, 0x40);
        (void)rig.create("\\", kGenericRead, 1, 0x01);
        (void)rig.message(m);
        (void)rig.devices->poll(100000);
      });
    // (whatever the damaged requests did: undone)
    unlink((tmp + "/Desktop/fuzz.txt").c_str());
    unlink((tmp + "/Desktop/fuzz2.txt").c_str());
  }
  {   // The patterns of FsRtlIsNameInExpression.
    CHECK(name_matches("*", "anything") && name_matches("*", "") && name_matches("*.*", "a.b") && name_matches("*.txt", "A.TXT"));
    CHECK(name_matches("?", "x") && !name_matches("?", "xy") && name_matches("a?c", "abc") && !name_matches("a?c", "ac"));
    CHECK(name_matches("<.txt", "file.txt") && name_matches("<.txt", "a.b.txt") && !name_matches("<.txt", "file.doc"));
    CHECK(name_matches("<\"*", "noext") && name_matches("<\"*", "has.ext"));           // "*.*" as Win32 sends it
    CHECK(name_matches(">>>>>>>>\">>>", "file.txt") && name_matches(">>>>>>>>\">>>", "a") && !name_matches(">>>>>>>>\">>>", "toolongname.txt"));
    CHECK(name_matches("*a*b*c*", "xxaxxbxxcxx") && !name_matches("*a*b*c*", "xxaxxcxxbxx"));
    CHECK(name_matches("\xC3\xA9?", "\xC3\xA9\xC3\xA8"));   // (one character, not one byte)
  }
  CHECK(a.live == 0);
}


// --- smart-card redirection (MS-RDPESC) ---------------------------------------------------------------------------------------------------

// NDR as the server's winscard writes it: referent ids for embedded pointers, the referents after the structure in field order.
struct Ndr {
  Bytes b;
  uint32_t ref = 0x00020000;
  void pad() { while (b.size() % 4) b.push_back(0); }
  Ndr& u32(uint32_t v) { pad(), le32(b, v); return *this; }
  Ndr& ptr(bool present = true) {
    u32(present ? ref : 0);
    ref += present ? 4 : 0;
    return *this;
  }
  Ndr& array(const Bytes& v) { u32(uint32_t(v.size())), add(b, v), pad(); return *this; }
  Ndr& fixed(const Bytes& v) { add(b, v); return *this; }
  Ndr& str(const std::string& s, bool wide) {
    const uint32_t n = uint32_t(s.size() + 1);
    u32(n), u32(0), u32(n);
    if (wide) add(b, utf16(s, true));
    else add(b, text(s)), b.push_back(0);
    pad();
    return *this;
  }
  // REDIR_SCARDCONTEXT and REDIR_SCARDHANDLE: the fixed parts; id() is a referent.
  Ndr& context_fixed() { return u32(4).ptr(); }
  Ndr& handle_fixed() { return u32(4).ptr().u32(4).ptr(); }
  Ndr& id(uint32_t v) {
    Bytes x;
    le32(x, v);
    return array(x);
  }
};
Bytes multi(const std::vector<std::string>& names, bool wide) {
  Bytes m;
  for (const std::string& n : names) {
    if (wide) add(m, utf16(n, true));
    else add(m, text(n)), m.push_back(0);
  }
  if (wide) m.push_back(0);
  m.push_back(0);
  return m;
}
// The type serialization headers around the NDR.
Bytes serialized(const Bytes& ndr) {
  Bytes m = {1, 0x10, 8, 0, 0xCC, 0xCC, 0xCC, 0xCC};
  Bytes body = ndr;
  while (body.size() % 8) body.push_back(0);
  le32(m, uint32_t(body.size())), le32(m, 0);
  add(m, body);
  return m;
}
struct Out {
  Bytes d;
  size_t p = 0;
  bool ok = true;
  uint32_t u32() {
    while (p % 4) ++p;
    if (p + 4 > d.size()) return ok = false, 0;
    const uint32_t v = get32(&d[p]);
    p += 4;
    return v;
  }
  Bytes take(size_t n) {
    if (p + n > d.size()) return ok = false, Bytes();
    Bytes v(d.begin() + long(p), d.begin() + long(p + n));
    p += n;
    return v;
  }
  Bytes array() { return take(u32()); }
};

struct SmartCardRig {
  TestAllocator& a;
  FakeHost host;
  smartcard::SmartCardManager manager;
  fakecard::FakeReader r1, r2;
  UniquePointer<RdpDevices> devices;
  uint32_t next_completion = 1;
  std::vector<Bytes> requests;   // (every DR_CONTROL_REQ made, for the damaged runs)

  explicit SmartCardRig(TestAllocator& alloc) : a(alloc), host(alloc), manager(alloc) {
    r2.card = false;
    CHECK(manager.add_reader(&r1) && manager.add_reader(&r2));
    (void)manager.poll();
    devices = UniquePointer<RdpDevices>::make(a, a, host, nullptr, StringView(), nullptr, StringView("PC-7"));
    devices->set_smart_cards(&manager);
    CHECK(devices->initialize());
    devices->channel_joined(1004);
    start();
  }
  ~SmartCardRig() {
    devices = UniquePointer<RdpDevices>();
    manager.remove_reader(&r1);
    manager.remove_reader(&r2);
  }
  bool message(const Bytes& m) { return devices->channel_message(view(m)); }
  void start() {
    Bytes announce;
    le16(announce, 1), le16(announce, 0x000D), le32(announce, 0x2A);
    CHECK(message(DeviceRig::core(0x496E, announce)));
    Bytes caps;
    le16(caps, 1), le16(caps, 0), le16(caps, 1), le16(caps, 44), le32(caps, 2), add(caps, Bytes(36, 0));
    CHECK(message(DeviceRig::core(0x5350, caps)));
    Bytes confirm;
    le16(confirm, 1), le16(confirm, 0x000C), le32(confirm, 0x2A);
    CHECK(message(DeviceRig::core(0x4343, confirm)));
    CHECK(message(DeviceRig::core(0x554C, {})));
    Bytes reply;
    le32(reply, 0x20), le32(reply, 0);
    CHECK(message(DeviceRig::core(0x6472, reply)));
  }
  // The DR_CONTROL_REQ of an IOCTL with this NDR.
  static Bytes control_request(uint32_t code, const Bytes& ndr, uint32_t output = 65536) {
    const Bytes input = serialized(ndr);
    Bytes b;
    le32(b, output), le32(b, uint32_t(input.size())), le32(b, code), add(b, Bytes(20, 0)), add(b, input);
    return b;
  }
  // One request of the device; its completion if one came now.
  Completion irp(uint32_t major, const Bytes& body) {
    const size_t before = host.sent.size();
    Bytes m;
    le32(m, 0x20), le32(m, 1), le32(m, next_completion), le32(m, major), le32(m, 0);
    add(m, body);
    const uint32_t id = next_completion++;
    CHECK(message(DeviceRig::core(0x4952, m)));
    if (host.sent.size() == before) return Completion();
    return DeviceRig::parse(host.sent.back().second, id);
  }
  Completion ioctl(uint32_t code, const Ndr& ndr, uint32_t output = 65536) {
    const Bytes body = control_request(code, ndr.b, output);
    requests.push_back(body);
    return irp(0x0E, body);
  }
  // The return structure of a completion (after OutputBufferLength and the 16 header bytes).
  static Out result(const Completion& c) {
    Out o;
    o.ok = c.valid && c.status == 0 && c.body.size() >= 20 && get32(&c.body[0]) == c.body.size() - 4 && c.body[4] == 1 && c.body[5] == 0x10 &&
           get32(&c.body[8]) == 0xCCCCCCCC && get32(&c.body[12]) == c.body.size() - 20 && (c.body.size() - 20) % 8 == 0;
    if (o.ok) o.d.assign(c.body.begin() + 20, c.body.end());
    return o;
  }
  // The last completion sent (a call answered by poll()).
  Completion last(uint32_t id) { return host.sent.empty() ? Completion() : DeviceRig::parse(host.sent.back().second, id); }

  uint32_t establish(uint32_t scope = 0) {
    Out o = result(ioctl(scard_ioctl::kEstablishContext, Ndr().u32(scope)));
    const uint32_t rc = o.u32(), length = o.u32(), present = o.u32();
    const Bytes id = o.array();
    CHECK(o.ok && rc == 0 && length == 4 && present && id.size() == 4);
    return id.size() == 4 ? get32(id.data()) : 0;
  }
  uint32_t simple(uint32_t code, uint32_t context) {
    Out o = result(ioctl(code, Ndr().context_fixed().id(context)));
    const uint32_t rc = o.u32();
    return o.ok ? rc : 0xDEAD;
  }
  uint32_t connect(uint32_t context, const std::string& reader, bool wide, uint32_t share, uint32_t* card, uint32_t* protocol) {
    Ndr n;
    n.ptr().context_fixed().u32(share).u32(3).str(reader, wide).id(context);
    Out o = result(ioctl(wide ? scard_ioctl::kConnectW : scard_ioctl::kConnectA, n));
    const uint32_t rc = o.u32();
    o.u32(), o.u32(), o.u32(), o.u32();
    *protocol = o.u32();
    if (rc == 0) {
      const Bytes c = o.array(), h = o.array();
      CHECK(c.size() == 4 && h.size() == 4 && get32(c.data()) == context);
      *card = h.size() == 4 ? get32(h.data()) : 0;
    }
    return o.ok ? rc : 0xDEAD;
  }
  // HCardAndDisposition_Call; 0xFFFF: no answer yet.
  uint32_t card_call(uint32_t code, uint32_t context, uint32_t card, uint32_t disposition) {
    Ndr n;
    n.handle_fixed().u32(disposition).id(context).id(card);
    const Completion c = ioctl(code, n);
    if (!c.valid) return 0xFFFF;
    Out o = result(c);
    const uint32_t rc = o.u32();
    return o.ok ? rc : 0xDEAD;
  }
  uint32_t transmit(uint32_t context, uint32_t card, const Bytes& apdu, Bytes* response, uint32_t capacity = 1024, bool recv_pci = true) {
    Ndr n;
    n.handle_fixed().u32(2).u32(0).ptr(false).u32(uint32_t(apdu.size())).ptr().ptr(recv_pci).u32(0).u32(capacity);
    n.id(context).id(card).array(apdu);
    if (recv_pci) n.u32(2).u32(0).ptr(false);
    Out o = result(ioctl(scard_ioctl::kTransmit, n));
    const uint32_t rc = o.u32();
    const uint32_t pci = o.u32();
    const uint32_t length = o.u32();
    const uint32_t data = o.u32();
    if (pci) CHECK(o.u32() == 2 && o.u32() == 0 && o.u32() == 0);
    response->clear();
    if (data) *response = o.array();
    CHECK(!data || response->size() == length);
    CHECK(rc != 0 || bool(pci) == recv_pci);
    return o.ok ? rc : 0xDEAD;
  }
  // GetStatusChange for two readers.
  Completion status_change(uint32_t context, uint32_t timeout, const uint32_t current[2], bool wide = true, const std::string& second = "Fake Reader 1") {
    Ndr n;
    n.context_fixed().u32(timeout).u32(2).ptr().id(context).u32(2);
    n.ptr().u32(current[0]).u32(0).u32(0).fixed(Bytes(36, 0));
    n.ptr().u32(current[1]).u32(0).u32(0).fixed(Bytes(36, 0));
    n.str("Fake Reader 0", wide).str(second, wide);
    return ioctl(wide ? scard_ioctl::kGetStatusChangeW : scard_ioctl::kGetStatusChangeA, n);
  }
  struct States {
    uint32_t rc = 0xDEAD, count = 0, current[2] = {}, event[2] = {}, atr_length[2] = {};
    Bytes atr[2];
  };
  static States states(const Completion& c) {
    States s;
    Out o = result(c);
    s.rc = o.u32();
    s.count = o.u32();
    if (o.u32()) {
      CHECK(o.u32() == s.count);
      for (uint32_t i = 0; i < s.count && i < 2; ++i) {
        s.current[i] = o.u32(), s.event[i] = o.u32(), s.atr_length[i] = o.u32();
        s.atr[i] = o.take(36);
      }
    }
    if (!o.ok) s.rc = 0xDEAD;
    return s;
  }
};

std::string from_multi(const Bytes& m, bool wide) {
  std::string out;
  if (wide) {
    for (size_t i = 0; i + 1 < m.size(); i += 2) out.push_back(m[i] ? char(m[i]) : '|');
  } else {
    for (uint8_t c : m) out.push_back(c ? char(c) : '|');
  }
  return out;
}

void test_smart_cards() {
  using namespace smartcard;
  TestAllocator a;
  {
    SmartCardRig rig(a);
    auto& sent = rig.host.sent;
    // The capabilities have the smart-card set and SpecialTypeDeviceCap 1; the device list has "SCARD" (type 0x20).
    CHECK(sent.size() == 4);
    if (sent.size() == 4) {
      const Bytes& caps = sent[2].second;
      const uint8_t* g = &caps[8];
      CHECK(get16(&caps[4]) == 2 && get32(g + 40) == 1 && get16(g + 44) == 5 && get16(g + 46) == 8 && get32(g + 48) == 1 && caps.size() == 8 + 44 + 8);
      const Bytes& list = sent[3].second;
      CHECK(get16(&list[2]) == 0x4441 && get32(&list[4]) == 1 && get32(&list[8]) == 0x20 && get32(&list[12]) == 0x20 &&
            std::string(reinterpret_cast<const char*>(&list[16]), 8) == std::string("SCARD\0\0\0", 8) && get32(&list[24]) == 0 && list.size() == 28);
    }
    // The device opens and closes.
    Completion c = rig.irp(0, Bytes(32, 0));
    CHECK(c.valid && c.status == 0 && c.body.size() == 5);
    c = rig.irp(2, Bytes(32, 0));
    CHECK(c.valid && c.status == 0);

    // Contexts.
    const uint32_t ctx = rig.establish(kScopeUser);
    CHECK(rig.devices->smart_card()->context_count() == 1);
    CHECK(rig.simple(scard_ioctl::kIsValidContext, ctx) == 0 && rig.simple(scard_ioctl::kIsValidContext, ctx + 77) == scard::kInvalidHandle);
    {
      Out o = SmartCardRig::result(rig.ioctl(scard_ioctl::kEstablishContext, Ndr().u32(9)));
      CHECK(o.u32() == scard::kInvalidValue && o.u32() == 0 && o.u32() == 0 && o.ok);
    }
    // A context of this computer (not the remote one's) is out of reach.
    uint32_t local = 0;
    CHECK(rig.manager.establish_context(kScopeUser, &local) == scard::kSuccess);
    CHECK(rig.simple(scard_ioctl::kIsValidContext, local) == scard::kInvalidHandle);

    // ListReaders and ListReaderGroups, A and W, with each kind of buffer.
    for (int wide = 0; wide < 2; ++wide) {
      const uint32_t code = wide ? scard_ioctl::kListReadersW : scard_ioctl::kListReadersA;
      Out o = SmartCardRig::result(rig.ioctl(code, Ndr().context_fixed().u32(0).ptr(false).u32(0).u32(0xFFFFFFFF).id(ctx)));
      uint32_t rc = o.u32(), length = o.u32(), present = o.u32();
      Bytes m = o.array();
      CHECK(o.ok && rc == 0 && present && length == m.size() && from_multi(m, wide) == "Fake Reader 0|Fake Reader 1||");
      o = SmartCardRig::result(rig.ioctl(code, Ndr().context_fixed().u32(0).ptr(false).u32(1).u32(0).id(ctx)));   // (a null buffer: the length)
      rc = o.u32(), length = o.u32(), present = o.u32();
      CHECK(o.ok && rc == 0 && length == (wide ? 58u : 29u) && !present);
      o = SmartCardRig::result(rig.ioctl(code, Ndr().context_fixed().u32(0).ptr(false).u32(0).u32(10).id(ctx)));
      rc = o.u32(), length = o.u32(), present = o.u32();
      CHECK(o.ok && rc == scard::kInsufficientBuffer && length == (wide ? 58u : 29u) && !present);
      const Bytes groups = multi({"SCard$DefaultReaders"}, wide);
      o = SmartCardRig::result(rig.ioctl(code, Ndr().context_fixed().u32(uint32_t(groups.size())).ptr().u32(0).u32(0xFFFFFFFF).id(ctx).array(groups)));
      rc = o.u32(), length = o.u32(), present = o.u32();
      CHECK(o.ok && rc == 0 && from_multi(o.array(), wide) == "Fake Reader 0|Fake Reader 1||");
      const Bytes none = multi({"Nobody's"}, wide);
      o = SmartCardRig::result(rig.ioctl(code, Ndr().context_fixed().u32(uint32_t(none.size())).ptr().u32(0).u32(0xFFFFFFFF).id(ctx).array(none)));
      CHECK(o.u32() == scard::kNoReadersAvailable && o.ok);
      o = SmartCardRig::result(rig.ioctl(wide ? scard_ioctl::kListReaderGroupsW : scard_ioctl::kListReaderGroupsA, Ndr().context_fixed().u32(0).u32(0xFFFFFFFF).id(ctx)));
      rc = o.u32(), length = o.u32(), present = o.u32();
      CHECK(o.ok && rc == 0 && from_multi(o.array(), wide) == "SCard$DefaultReaders|SCard$AllReaders||");
    }
    // The reader and group database.
    auto one = [&](uint32_t code, const std::string& s, bool wide) {
      Out o = SmartCardRig::result(rig.ioctl(code, Ndr().context_fixed().ptr().id(ctx).str(s, wide)));
      const uint32_t rc = o.u32();
      return o.ok ? rc : 0xDEAD;
    };
    auto two = [&](uint32_t code, const std::string& s1, const std::string& s2, bool wide) {
      Out o = SmartCardRig::result(rig.ioctl(code, Ndr().context_fixed().ptr().ptr().id(ctx).str(s1, wide).str(s2, wide)));
      const uint32_t rc = o.u32();
      return o.ok ? rc : 0xDEAD;
    };
    CHECK(one(scard_ioctl::kIntroduceReaderGroupA, "Desk", false) == 0 && one(scard_ioctl::kIntroduceReaderGroupW, "Lab", true) == 0);
    CHECK(two(scard_ioctl::kAddReaderToGroupA, "Fake Reader 0", "Desk", false) == 0 && two(scard_ioctl::kAddReaderToGroupW, "Fake Reader 1", "Lab", true) == 0);
    {
      const Bytes desk = multi({"Desk"}, true);
      Out o = SmartCardRig::result(rig.ioctl(scard_ioctl::kListReadersW, Ndr().context_fixed().u32(uint32_t(desk.size())).ptr().u32(0).u32(0xFFFFFFFF).id(ctx).array(desk)));
      o.u32(), o.u32(), o.u32();
      CHECK(from_multi(o.array(), true) == "Fake Reader 0||" && o.ok);
    }
    CHECK(two(scard_ioctl::kRemoveReaderFromGroupA, "Fake Reader 0", "Desk", false) == 0 && two(scard_ioctl::kRemoveReaderFromGroupW, "Fake Reader 1", "Lab", true) == 0);
    CHECK(one(scard_ioctl::kForgetReaderGroupA, "Desk", false) == 0 && one(scard_ioctl::kForgetReaderGroupW, "Lab", true) == 0);
    CHECK(two(scard_ioctl::kIntroduceReaderW, "Front", "Fake Reader 0", true) == 0 && two(scard_ioctl::kIntroduceReaderA, "Front", "Fake Reader 1", false) == scard::kDuplicateReader);
    {
      Out o = SmartCardRig::result(rig.ioctl(scard_ioctl::kGetDeviceTypeId, Ndr().context_fixed().ptr().id(ctx).str("Front", true)));
      CHECK(o.u32() == 0 && o.u32() == kReaderTypeUsb && o.ok);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kGetReaderIcon, Ndr().context_fixed().ptr().id(ctx).str("Front", true)));
      CHECK(o.u32() == scard::kFileNotFound && o.u32() == 0 && o.u32() == 0 && o.ok);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kGetDeviceTypeId, Ndr().context_fixed().ptr().id(ctx).str("Nobody", true)));
      CHECK(o.u32() == scard::kUnknownReader && o.ok);
    }
    CHECK(one(scard_ioctl::kForgetReaderA, "Front", false) == 0 && one(scard_ioctl::kForgetReaderW, "Front", true) == scard::kUnknownReader);
    {
      Out o = SmartCardRig::result(rig.ioctl(scard_ioctl::kAccessStartedEvent, Ndr().u32(0)));
      CHECK(o.u32() == 0 && o.ok);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kReleaseStartedEvent, Ndr().u32(0)));
      CHECK(o.u32() == 0 && o.ok);
    }

    // GetStatusChange: an unaware caller is answered at once, A and W.
    const uint32_t unaware[2] = {0, 0};
    for (int wide = 0; wide < 2; ++wide) {
      SmartCardRig::States s = SmartCardRig::states(rig.status_change(ctx, 0, unaware, wide));
      CHECK(s.rc == 0 && s.count == 2 && (s.event[0] & (kStatePresent | kStateChanged)) == (kStatePresent | kStateChanged) && (s.event[1] & kStateEmpty) &&
            s.atr_length[0] == rig.r1.atr.size() && Bytes(s.atr[0].begin(), s.atr[0].begin() + long(rig.r1.atr.size())) == rig.r1.atr);
    }
    SmartCardRig::States s = SmartCardRig::states(rig.status_change(ctx, 0, unaware));
    uint32_t known[2] = {s.event[0] & ~kStateChanged, s.event[1] & ~kStateChanged};
    // Nothing changes: a time-out of 0 is answered at once; one of 200 ms waits, and is answered when its time is up.
    CHECK(SmartCardRig::states(rig.status_change(ctx, 0, known)).rc == scard::kTimeout);
    c = rig.status_change(ctx, 200, known);
    CHECK(!c.valid && rig.devices->smart_card()->waiting());
    const uint32_t waiting_id = rig.next_completion - 1;
    hardware_clock::now_us += 100000;
    CHECK(rig.devices->poll(0) && rig.devices->smart_card()->wait_count() == 1);
    hardware_clock::now_us += 150000;
    CHECK(rig.devices->poll(0) && rig.devices->smart_card()->wait_count() == 0);
    s = SmartCardRig::states(rig.last(waiting_id));
    CHECK(s.rc == scard::kTimeout && s.count == 2 && s.current[0] == known[0]);
    // A card comes into the second reader while a call waits without end.
    c = rig.status_change(ctx, kInfinite, known);
    CHECK(!c.valid);
    const uint32_t insert_id = rig.next_completion - 1;
    CHECK(rig.devices->poll(0) && rig.devices->smart_card()->waiting());
    rig.r2.insert_card();
    (void)rig.manager.poll();
    CHECK(rig.devices->poll(0) && !rig.devices->smart_card()->waiting());
    s = SmartCardRig::states(rig.last(insert_id));
    CHECK(s.rc == 0 && (s.event[1] & kStateChanged) && (s.event[1] & kStatePresent));
    known[1] = s.event[1] & ~kStateChanged;
    // Cancel ends the wait.
    c = rig.status_change(ctx, kInfinite, known);
    const uint32_t cancelled_id = rig.next_completion - 1;
    CHECK(!c.valid && rig.devices->smart_card()->waiting());
    const size_t before_cancel = sent.size();
    CHECK(rig.simple(scard_ioctl::kCancel, ctx) == 0);
    CHECK(sent.size() == before_cancel + 2 && !rig.devices->smart_card()->waiting());
    if (sent.size() == before_cancel + 2) CHECK(SmartCardRig::states(DeviceRig::parse(sent[before_cancel].second, cancelled_id)).rc == scard::kCancelled);
    // An unknown reader is SCARD_STATE_UNKNOWN; more states than the IDL's range is a call that does not decode.
    s = SmartCardRig::states(rig.status_change(ctx, 0, unaware, true, "Nobody"));
    CHECK(s.rc == 0 && (s.event[1] & kStateUnknownBit));
    {
      Ndr n;
      n.context_fixed().u32(0).u32(12).ptr().id(ctx);
      c = rig.ioctl(scard_ioctl::kGetStatusChangeW, n);
      CHECK(c.valid && c.status == 0xC000000D && c.body.size() == 4);
    }

    // LocateCards (once the card type is known) and LocateCardsByATR.
    const uint8_t provider[16] = {};
    CHECK(rig.manager.introduce_card_type(local, "YubiKey", provider, view(rig.r1.atr), view(Bytes(rig.r1.atr.size(), 0xFF))) == scard::kSuccess);
    for (int wide = 0; wide < 2; ++wide) {
      const Bytes cards = multi({"YubiKey"}, wide);
      Ndr n;
      n.context_fixed().u32(uint32_t(cards.size())).ptr().u32(1).ptr().id(ctx).array(cards).u32(1).ptr().u32(0).u32(0).u32(0).fixed(Bytes(36, 0)).str("Fake Reader 0", wide);
      s = SmartCardRig::states(rig.ioctl(wide ? scard_ioctl::kLocateCardsW : scard_ioctl::kLocateCardsA, n));
      CHECK(s.rc == 0 && s.count == 1 && (s.event[0] & kStateAtrMatch));
      Bytes atr(36, 0), mask(36, 0);
      for (size_t i = 0; i < rig.r1.atr.size(); ++i) atr[i] = rig.r1.atr[i], mask[i] = i < 2 ? 0xFF : 0;
      Ndr m;
      m.context_fixed().u32(1).ptr().u32(1).ptr().id(ctx).u32(1).u32(uint32_t(rig.r1.atr.size())).fixed(atr).fixed(mask).u32(1).ptr().u32(0).u32(0).u32(0).fixed(Bytes(36, 0)).str("Fake Reader 0", wide);
      s = SmartCardRig::states(rig.ioctl(wide ? scard_ioctl::kLocateCardsByAtrW : scard_ioctl::kLocateCardsByAtrA, m));
      CHECK(s.rc == 0 && s.count == 1 && (s.event[0] & kStateAtrMatch));
    }

    // Connect, Status, State, Transmit, Control, attributes.
    uint32_t card = 0, protocol = 0;
    CHECK(rig.connect(ctx, "Fake Reader 0", true, kShareShared, &card, &protocol) == 0 && card && protocol == kProtocolT1);
    uint32_t card2 = 0;
    CHECK(rig.connect(ctx, "Nobody", false, kShareShared, &card2, &protocol) == scard::kUnknownReader);
    CHECK(rig.connect(ctx, "Fake Reader 1", false, kShareShared, &card2, &protocol) == 0 && protocol == kProtocolT1);
    for (int wide = 0; wide < 2; ++wide) {
      Out o = SmartCardRig::result(rig.ioctl(wide ? scard_ioctl::kStatusW : scard_ioctl::kStatusA, Ndr().handle_fixed().u32(0).u32(0xFFFFFFFF).u32(32).id(ctx).id(card)));
      const uint32_t rc = o.u32(), length = o.u32(), present = o.u32(), state = o.u32(), proto = o.u32();
      const Bytes atr = o.take(32);
      const uint32_t atr_length = o.u32();
      const Bytes names = present ? o.array() : Bytes();
      CHECK(o.ok && rc == 0 && state == kSpecific && proto == kProtocolT1 && atr_length == rig.r1.atr.size() && length == names.size() &&
            from_multi(names, wide) == "Fake Reader 0||" && Bytes(atr.begin(), atr.begin() + long(atr_length)) == rig.r1.atr);
    }
    {
      Out o = SmartCardRig::result(rig.ioctl(scard_ioctl::kState, Ndr().handle_fixed().u32(0).u32(36).id(ctx).id(card)));
      const uint32_t rc = o.u32(), state = o.u32(), proto = o.u32(), length = o.u32(), present = o.u32();
      CHECK(o.ok && rc == 0 && state == kSpecific && proto == kProtocolT1 && length == rig.r1.atr.size() && present && o.array() == rig.r1.atr);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kState, Ndr().handle_fixed().u32(0).u32(4).id(ctx).id(card)));
      CHECK(o.u32() == scard::kInsufficientBuffer && o.ok);
    }
    Bytes response;
    CHECK(rig.transmit(ctx, card, {0x80, 0x10, 0, 0, 3, 7, 8, 9}, &response) == 0 && response == Bytes({7, 8, 9, 0x90, 0x00}));
    CHECK(rig.transmit(ctx, card, {0x80, 0x10, 0, 0, 3, 7, 8, 9}, &response, 1024, false) == 0 && response == Bytes({7, 8, 9, 0x90, 0x00}));
    CHECK(rig.transmit(ctx, card, {0x80, 0x10, 0, 0, 3, 7, 8, 9}, &response, 2) == scard::kInsufficientBuffer && response.empty());
    CHECK(rig.transmit(ctx, card + 1000, {0x80, 0x14, 0, 0, 2}, &response) == scard::kInvalidHandle);
    {
      // A card handle of a context of this computer is out of reach.
      uint32_t local_card = 0, p = 0;
      CHECK(rig.manager.connect(local, "Fake Reader 0", kShareShared, kProtocolT1, &local_card, &p) == scard::kSuccess);
      CHECK(rig.transmit(local, local_card, {0x80, 0x14, 0, 0, 2}, &response) == scard::kInvalidHandle);
      CHECK(rig.manager.disconnect(local_card, kLeaveCard) == scard::kSuccess);
    }
    {
      Out o = SmartCardRig::result(rig.ioctl(scard_ioctl::kControl, Ndr().handle_fixed().u32(ioctl::kCcidEscape).u32(2).ptr().u32(0).u32(64).id(ctx).id(card).array({5, 6})));
      const uint32_t rc = o.u32(), length = o.u32(), present = o.u32();
      CHECK(o.ok && rc == 0 && length == 2 && present && o.array() == Bytes({5, 6}));
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kControl, Ndr().handle_fixed().u32(ioctl::kCcidEscape).u32(2).ptr().u32(0).u32(1).id(ctx).id(card).array({5, 6})));
      CHECK(o.u32() == scard::kInsufficientBuffer && o.u32() == 2 && o.u32() == 0 && o.ok);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kGetAttrib, Ndr().handle_fixed().u32(attr::kAtrString).u32(0).u32(0xFFFFFFFF).id(ctx).id(card)));
      CHECK(o.u32() == 0 && o.u32() == rig.r1.atr.size() && o.u32() && o.array() == rig.r1.atr && o.ok);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kGetAttrib, Ndr().handle_fixed().u32(attr::kAtrString).u32(1).u32(0).id(ctx).id(card)));
      CHECK(o.u32() == 0 && o.u32() == rig.r1.atr.size() && o.u32() == 0 && o.ok);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kGetAttrib, Ndr().handle_fixed().u32(attr::kAtrString).u32(0).u32(3).id(ctx).id(card)));
      CHECK(o.u32() == scard::kInsufficientBuffer && o.ok);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kSetAttrib, Ndr().handle_fixed().u32(attr::kSupressT1IfsRequest).u32(4).ptr().id(ctx).id(card).array({1, 0, 0, 0})));
      CHECK(o.u32() == 0 && o.ok && rig.r1.suppress);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kGetTransmitCount, Ndr().handle_fixed().id(ctx).id(card)));
      CHECK(o.u32() == 0 && o.u32() == 3 && o.ok);
    }
    // Transactions: the second handle's BeginTransaction waits for the first's EndTransaction.
    CHECK(rig.card_call(scard_ioctl::kBeginTransaction, ctx, card, 0) == 0);
    {
      const uint32_t ctx2 = rig.establish();
      uint32_t other = 0;
      CHECK(rig.connect(ctx2, "Fake Reader 0", false, kShareShared, &other, &protocol) == 0);
      CHECK(rig.card_call(scard_ioctl::kBeginTransaction, ctx2, other, 0) == 0xFFFF && rig.devices->smart_card()->waiting());
      const uint32_t begin_id = rig.next_completion - 1;
      CHECK(rig.devices->poll(0) && rig.devices->smart_card()->waiting());
      CHECK(rig.card_call(scard_ioctl::kEndTransaction, ctx, card, kLeaveCard) == 0);
      CHECK(rig.devices->poll(0) && !rig.devices->smart_card()->waiting());
      Out o = SmartCardRig::result(rig.last(begin_id));
      CHECK(o.u32() == 0 && o.ok);
      CHECK(rig.card_call(scard_ioctl::kEndTransaction, ctx2, other, kLeaveCard) == 0 && rig.card_call(scard_ioctl::kEndTransaction, ctx2, other, kLeaveCard) == scard::kNotTransacted);
      // A reset through one handle: SCARD_W_RESET_CARD through the other until it reconnects.
      CHECK(rig.card_call(scard_ioctl::kBeginTransaction, ctx2, other, 0) == 0 && rig.card_call(scard_ioctl::kEndTransaction, ctx2, other, kResetCard) == 0);
      CHECK(rig.transmit(ctx, card, {0x80, 0x14, 0, 0, 2}, &response) == scard::kResetCard);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kReconnect, Ndr().handle_fixed().u32(kShareShared).u32(kProtocolT1).u32(kLeaveCard).id(ctx).id(card)));
      CHECK(o.u32() == 0 && o.u32() == kProtocolT1 && o.ok);
      CHECK(rig.transmit(ctx, card, {0x80, 0x14, 0, 0, 2}, &response) == 0);
      // A transaction that waits ends when its context is released.
      CHECK(rig.card_call(scard_ioctl::kBeginTransaction, ctx, card, 0) == 0);
      CHECK(rig.card_call(scard_ioctl::kBeginTransaction, ctx2, other, 0) == 0xFFFF);
      const uint32_t released_id = rig.next_completion - 1;
      const size_t before = sent.size();
      CHECK(rig.simple(scard_ioctl::kReleaseContext, ctx2) == 0 && sent.size() == before + 2);
      if (sent.size() == before + 2) {
        Out w = SmartCardRig::result(DeviceRig::parse(sent[before].second, released_id));
        CHECK(w.u32() == scard::kCancelled && w.ok);
      }
      CHECK(rig.card_call(scard_ioctl::kEndTransaction, ctx, card, kLeaveCard) == 0);
    }
    // Removal: SCARD_W_REMOVED_CARD.
    rig.r2.remove_card();
    (void)rig.manager.poll();
    CHECK(rig.transmit(ctx, card2, {0x80, 0x14, 0, 0, 2}, &response) == scard::kRemovedCard);
    CHECK(rig.card_call(scard_ioctl::kDisconnect, ctx, card2, kLeaveCard) == 0);

    // The card cache.
    {
      const Bytes uuid = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
      Ndr w;
      w.ptr().context_fixed().ptr().u32(1).u32(3).ptr().str("cardid", false).id(ctx).fixed(uuid).array({7, 7, 7});
      Out o = SmartCardRig::result(rig.ioctl(scard_ioctl::kWriteCacheA, w));
      CHECK(o.u32() == 0 && o.ok);
      Ndr r;
      r.ptr().context_fixed().ptr().u32(1).u32(0).u32(0xFFFFFFFF).str("cardid", true).id(ctx).fixed(uuid);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kReadCacheW, r));
      CHECK(o.u32() == 0 && o.u32() == 3 && o.u32() && o.array() == Bytes({7, 7, 7}) && o.ok);
      Ndr stale;
      stale.ptr().context_fixed().ptr().u32(2).u32(0).u32(0xFFFFFFFF).str("cardid", false).id(ctx).fixed(uuid);
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kReadCacheA, stale));
      CHECK(o.u32() == scard::kCacheItemStale && o.ok);
      Ndr w2;
      w2.ptr().context_fixed().ptr().u32(1).u32(1).ptr().str("other", true).id(ctx).fixed(uuid).array({1});
      o = SmartCardRig::result(rig.ioctl(scard_ioctl::kWriteCacheW, w2));
      CHECK(o.u32() == 0 && o.ok);
    }
    // An answer longer than the server's output buffer: STATUS_BUFFER_TOO_SMALL; an IOCTL that is not MS-RDPESC's: STATUS_NOT_SUPPORTED.
    c = rig.ioctl(scard_ioctl::kListReadersW, Ndr().context_fixed().u32(0).ptr(false).u32(0).u32(0xFFFFFFFF).id(ctx), 24);
    CHECK(c.valid && c.status == 0xC0000023);
    c = rig.ioctl(0x00090300, Ndr().u32(0));
    CHECK(c.valid && c.status == 0xC00000BB);
    {
      // Headers that are not the type serialization's.
      Bytes body = SmartCardRig::control_request(scard_ioctl::kIsValidContext, Ndr().context_fixed().id(ctx).b);
      body[32 + 4] = 0xCD;
      c = rig.irp(0x0E, body);
      CHECK(c.valid && c.status == 0xC000000D);
    }
    CHECK(rig.card_call(scard_ioctl::kDisconnect, ctx, card, kLeaveCard) == 0);
    CHECK(rig.simple(scard_ioctl::kReleaseContext, ctx) == 0 && rig.devices->smart_card()->context_count() == 0);
    CHECK(rig.simple(scard_ioctl::kIsValidContext, ctx) == scard::kInvalidHandle);
    // The channel going away releases what the remote computer left open.
    const uint32_t left = rig.establish();
    uint32_t left_card = 0;
    CHECK(rig.connect(left, "Fake Reader 0", true, kShareExclusive, &left_card, &protocol) == 0);
    std::vector<Bytes> requests = rig.requests;
    rig.devices = UniquePointer<RdpDevices>();
    uint32_t again = 0;
    CHECK(rig.manager.connect(local, "Fake Reader 0", kShareExclusive, kProtocolT1, &again, &protocol) == scard::kSuccess);
    CHECK(rig.manager.forget_card_type(local, "YubiKey") == scard::kSuccess && rig.manager.release_context(local) == scard::kSuccess);

    // Damaged calls: cut short, bits flipped, and each 4-byte field made huge. Each goes to a session that has a context and a card.
    uint64_t seed = 900;
    uint32_t runs = 0;
    for (const Bytes& r : requests) {
      auto feed = [&](const Bytes& m) {
        SmartCardRig fuzz(a);
        const uint32_t fctx = fuzz.establish();
        uint32_t fcard = 0, fp = 0;
        (void)fuzz.connect(fctx, "Fake Reader 0", true, kShareShared, &fcard, &fp);
        (void)fuzz.irp(0x0E, m);
        (void)fuzz.devices->poll(0);
        ++runs;
      };
      damage(r, 40, seed++, feed);
      for (size_t at = 32 + 16; at + 4 <= r.size(); at += 4) {
        Bytes huge = r;
        huge[at] = huge[at + 1] = huge[at + 2] = 0xFF, huge[at + 3] = 0x7F;
        feed(huge);
      }
    }
    CHECK(runs > 1000);
  }
  CHECK(a.live == 0);
}

// --- serial and parallel ports (MS-RDPESP) --------------------------------------------------------------------------------------------

// The answers a redirected port gives.
struct Answers final : IIoCompletions {
  struct Done {
    uint32_t device = 0, completion = 0, status = 0xFFFFFFFF;
    Bytes body;
  };
  std::vector<Done> done;
  bool complete(uint32_t device, uint32_t completion, uint32_t status, ConstByteView body) override {
    done.push_back({device, completion, status, bytes_of(body)});
    return true;
  }
  bool has(uint32_t id) const {
    for (const Done& d : done)
      if (d.completion == id) return true;
    return false;
  }
  // The answer to `id`, taken out (status 0xFFFFFFFF: none came).
  Done take(uint32_t id) {
    for (size_t i = 0; i < done.size(); ++i)
      if (done[i].completion == id) {
        Done d = done[i];
        done.erase(done.begin() + long(i));
        return d;
      }
    return Done();
  }
};

// A serial port driver as the tests want it: bytes go out only when send() says they have, come in with receive().
struct FakeSerial final : hardware::ISerialPort {
  bool is_present = true, opened = false, events_reported = true, options_ok = true;
  int opens = 0, closes = 0;
  hardware::SerialConfig cfg;
  hardware::SerialOptions opts;
  std::deque<uint8_t> rx, txq;
  Bytes wire;
  size_t tx_room = 64;
  uint8_t line_state = 0;
  bool brk = false, held = false;
  int immediate = -1;
  uint32_t events = 0, errors = 0, holds = 0, queue = 4096;
  uint8_t mcr = 0x0B, fcr = 0;
  hardware::SerialStatistics stats;

  const char* name() const override { return "COM1"; }
  bool initialize() override { return true; }
  bool present() const override { return is_present; }
  void shutdown() override {}
  bool open(const hardware::SerialConfig& c) override {
    if (!c.valid()) return false;
    cfg = c, opened = true, ++opens;
    return true;
  }
  void close() override { opened = false, ++closes; }
  hardware::SerialState state() const override { return opened ? hardware::SerialState::Open : hardware::SerialState::Closed; }
  const hardware::SerialConfig& config() const override { return cfg; }
  uint32_t write(ConstByteView d) override {
    const size_t n = std::min<size_t>(d.size(), tx_room > txq.size() ? tx_room - txq.size() : 0);
    for (size_t i = 0; i < n; ++i) txq.push_back(d[i]);
    return uint32_t(n);
  }
  uint32_t read(ByteView out) override {
    size_t n = 0;
    while (n < out.size() && !rx.empty()) out[n++] = rx.front(), rx.pop_front();
    return uint32_t(n);
  }
  uint32_t bytes_readable() const override { return uint32_t(rx.size()); }
  uint32_t bytes_writable() const override { return uint32_t(tx_room - txq.size()); }
  bool transmit_pending() const override { return !txq.empty() || immediate >= 0; }
  void discard_input() override { rx.clear(); }
  void poll() override {}
  uint8_t lines() const override { return line_state; }
  void set_lines(uint8_t v) override { line_state = uint8_t((line_state & 0x0F) | (v & 0x30)); }
  void set_break(bool on) override { brk = on; }
  hardware::SerialStatistics statistics() const override { return stats; }
  bool configure(const hardware::SerialConfig& c) override {
    if (!c.valid()) return false;
    cfg = c;
    return true;
  }
  bool set_options(const hardware::SerialOptions& o) override {
    if (!options_ok && !o.plain()) return false;
    opts = o;
    return true;
  }
  bool reports_events() const override { return events_reported; }
  uint32_t take_events() override { return std::exchange(events, 0u); }
  uint32_t take_errors() override { return std::exchange(errors, 0u); }
  uint32_t hold_reasons() const override { return holds; }
  uint32_t bytes_queued_for_send() const override { return uint32_t(txq.size()); }
  void discard_output() override { txq.clear(); }
  bool write_immediate(uint8_t b) override {
    if (immediate >= 0) return false;
    immediate = b;
    return true;
  }
  bool immediate_pending() const override { return immediate >= 0; }
  void set_transmit_hold(bool h) override { held = h; }
  bool set_receive_queue_size(uint32_t b) override { return queue = b, true; }
  uint32_t receive_queue_size() const override { return queue; }
  bool modem_control(uint8_t* v) const override { return *v = mcr, true; }
  bool set_modem_control(uint8_t v) override { return mcr = v, true; }
  bool set_fifo_control(uint8_t v) override { return fcr = v, true; }
  void clear_statistics() override { stats = {}; }
  // The line takes `n` bytes (the immediate one first).
  void send(size_t n) {
    if (n && immediate >= 0) wire.push_back(uint8_t(immediate)), immediate = -1, --n, ++stats.bytes_sent;
    while (n-- && !txq.empty()) wire.push_back(txq.front()), txq.pop_front(), ++stats.bytes_sent;
    if (txq.empty() && immediate < 0) events |= hardware::SerialEvent::kTxEmpty;
  }
  void receive(const Bytes& b) {
    for (uint8_t c : b) rx.push_back(c);
    stats.bytes_received += b.size();
    events |= hardware::SerialEvent::kRxChar;
  }
};

constexpr uint32_t kOk = 0, kStatusTimeout = 0x102, kInvalidParameter = 0xC000000D, kBufferTooSmall = 0xC0000023, kInvalidDeviceRequest = 0xC0000010,
                   kCancelled = 0xC0000120, kAccessDenied = 0xC0000022, kNoSuchDevice = 0xC000000E, kIoTimeout = 0xC00000B5;

// One redirected port and its requests, with the time.
template <class Port>
struct PortRig {
  TestAllocator& a;
  Answers answers;
  UniquePointer<Port> port;
  uint64_t now = 5000;
  uint32_t next = 1, file = 0;
  std::vector<Bytes> keep;   // the bodies the requests point into
  explicit PortRig(TestAllocator& alloc) : a(alloc) {}
  // One request; its id. `reply` is the answer if it came at once.
  uint32_t send(uint32_t major, const Bytes& body, uint32_t file_id) {
    keep.push_back(body);
    DeviceIoRequest r;
    r.device_id = 0x40, r.file_id = file_id, r.completion_id = next++, r.major = major;
    r.body = view(keep.back());
    CHECK(port->handle(r, now));
    return r.completion_id;
  }
  Answers::Done now_answer(uint32_t id) { return answers.take(id); }
  Answers::Done create(uint32_t options = 0) {
    Bytes b;
    le32(b, 0xC0000000u), le64(b, 0), le32(b, 0), le32(b, 0), le32(b, 1), le32(b, options), le32(b, 10), add(b, utf16("COM1", true));
    Answers::Done d = answers.take(send(0, b, 0));
    if (d.status == 0 && d.body.size() == 5) file = get32(d.body.data());
    return d;
  }
  uint32_t ioctl_id(uint32_t code, const Bytes& in, uint32_t out_length = 256) {
    Bytes b;
    le32(b, out_length), le32(b, uint32_t(in.size())), le32(b, code), add(b, Bytes(20, 0)), add(b, in);
    return send(0x0E, b, file);
  }
  Answers::Done ioctl(uint32_t code, const Bytes& in = {}, uint32_t out_length = 256) { return answers.take(ioctl_id(code, in, out_length)); }
  uint32_t read_id(uint32_t length) {
    Bytes b;
    le32(b, length), le64(b, 0), add(b, Bytes(20, 0));
    return send(3, b, file);
  }
  uint32_t write_id(const Bytes& data) {
    Bytes b;
    le32(b, uint32_t(data.size())), le64(b, 0), add(b, Bytes(20, 0)), add(b, data);
    return send(4, b, file);
  }
  Answers::Done close() { return answers.take(send(2, Bytes(32, 0), file)); }
  void poll(uint64_t at) {
    now = at;
    CHECK(port->poll(now));
  }
};

Bytes operator+(Bytes left, const Bytes& right) {
  left.insert(left.end(), right.begin(), right.end());
  return left;
}
Bytes u32s(std::initializer_list<uint32_t> values) {
  Bytes b;
  for (uint32_t v : values) le32(b, v);
  return b;
}
uint32_t answer32(const Answers::Done& d) { return d.body.size() == 8 && get32(d.body.data()) == 4 ? get32(&d.body[4]) : 0xDEADBEEF; }
// A read's data, if it came with `status`.
bool read_answer(const Answers::Done& d, uint32_t status, const Bytes& data) {
  return d.status == status && d.body.size() == 4 + data.size() && get32(d.body.data()) == data.size() && Bytes(d.body.begin() + 4, d.body.end()) == data;
}
bool write_answer(const Answers::Done& d, uint32_t status, uint32_t count) {
  return d.status == status && d.body.size() == 5 && get32(d.body.data()) == count;
}

using SerialRig = PortRig<RedirectedSerialPort>;
namespace sio = serial_ioctl;

SharedPointer<FakeSerial> serial_rig(SerialRig& rig) {
  SharedPointer<FakeSerial> fake = SharedPointer<FakeSerial>::make(rig.a);
  rig.port = UniquePointer<RedirectedSerialPort>::make(rig.a, rig.a, SharedPointer<hardware::ISerialPort>(fake), 0x40, rig.answers);
  return fake;
}

void test_serial_settings() {
  TestAllocator a;
  {
    SerialRig rig(a);
    SharedPointer<FakeSerial> fake = serial_rig(rig);
    // --- create: serial.sys's settings, one handle at a time, not a directory
    Answers::Done d = rig.create();
    CHECK(d.status == kOk && d.body.size() == 5 && rig.file != 0 && d.body[4] == 0);
    CHECK(fake->opened && fake->cfg.baud == 1200 && fake->cfg.data_bits == 7 && fake->cfg.parity == hardware::SerialParity::Even);
    CHECK((fake->line_state & (hardware::SerialLines::kDtr | hardware::SerialLines::kRts)) == (hardware::SerialLines::kDtr | hardware::SerialLines::kRts));
    const uint32_t first = rig.file;
    CHECK(rig.create().status == kAccessDenied);
    CHECK(rig.create(1).status == 0xC0000103);
    rig.file = first;
    // --- baud rate
    CHECK(answer32(rig.ioctl(sio::kGetBaudRate)) == 1200);
    CHECK(rig.ioctl(sio::kSetBaudRate, u32s({9600})).status == kOk && fake->cfg.baud == 9600 && answer32(rig.ioctl(sio::kGetBaudRate)) == 9600);
    CHECK(rig.ioctl(sio::kSetBaudRate, u32s({0})).status == kInvalidParameter && fake->cfg.baud == 9600);
    CHECK(rig.ioctl(sio::kSetBaudRate, Bytes{1, 2}).status == kBufferTooSmall);
    CHECK(rig.ioctl(sio::kGetBaudRate, {}, 2).status == kBufferTooSmall);
    // --- line control: StopBits, Parity, WordLength
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{0, 0, 8}).status == kOk);
    d = rig.ioctl(sio::kGetLineControl);
    CHECK(d.status == kOk && d.body == Bytes({3, 0, 0, 0, 0, 0, 8}));
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{1, 0, 8}).status == kInvalidParameter);   // 1.5 stop bits only with 5 data bits
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{2, 0, 5}).status == kInvalidParameter);   // 2 not with 5
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{0, 5, 8}).status == kInvalidParameter);
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{0, 0, 9}).status == kInvalidParameter);
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{1, 1, 5}).status == kOk && fake->cfg.stop_bits == hardware::SerialStopBits::Two && fake->cfg.data_bits == 5);
    CHECK(rig.ioctl(sio::kGetLineControl).body == Bytes({3, 0, 0, 0, 1, 1, 5}));
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{2, 2, 7}).status == kOk && rig.ioctl(sio::kGetLineControl).body == Bytes({3, 0, 0, 0, 2, 2, 7}));
    CHECK(rig.ioctl(sio::kSetLineControl, Bytes{0, 0}).status == kBufferTooSmall);
    // --- handflow: the defaults, the checks, what reaches the driver
    d = rig.ioctl(sio::kGetHandflow);
    CHECK(d.body == Bytes({16, 0, 0, 0}) + u32s({1, 0x40, 2048, 512}));
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x04, 0x40, 10, 10})).status == kInvalidParameter);        // a reserved control bit
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x03, 0x40, 10, 10})).status == kInvalidParameter);        // DTR mask 3
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x01, 0x100, 10, 10})).status == kInvalidParameter);       // a reserved flow bit
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x01, 0x40, 0xFFFFFFFF, 10})).status == kInvalidParameter);  // a negative limit
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x01, 0x40, 5000, 10})).status == kInvalidParameter);      // more than the queue
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x0A, 0x83, 100, 200})).status == kOk);
    CHECK(fake->opts.dtr == hardware::SerialLineControl::Handshake && fake->opts.rts == hardware::SerialLineControl::Handshake && fake->opts.cts_handshake &&
          !fake->opts.dsr_handshake && fake->opts.xon_xoff_transmit && fake->opts.xon_xoff_receive && fake->opts.xon_limit == 100 &&
          fake->opts.xoff_limit == 200 && fake->opts.xon_char == 0x11 && fake->opts.xoff_char == 0x13);
    CHECK(rig.ioctl(sio::kGetHandflow).body == Bytes({16, 0, 0, 0}) + u32s({0x0A, 0x83, 100, 200}));
    // (the handshakes own DTR and RTS)
    CHECK(rig.ioctl(sio::kSetDtr).status == kInvalidParameter && rig.ioctl(sio::kClrRts).status == kInvalidParameter);
    // XON the same as XOFF with XON/XOFF flow control: refused.
    CHECK(rig.ioctl(sio::kSetChars, Bytes{0x1A, 0, 0, 0, 0x11, 0x11}).status == kInvalidParameter);
    CHECK(rig.ioctl(sio::kSetChars, Bytes{0x1A, '?', 0x7F, '\n', 0x11, 0x13}).status == kOk);
    CHECK(rig.ioctl(sio::kGetChars).body == Bytes({6, 0, 0, 0, 0x1A, '?', 0x7F, '\n', 0x11, 0x13}));
    CHECK(fake->opts.event_char == '\n' && fake->opts.error_char == '?' && fake->opts.break_char == 0x7F);
    // The escape character for the line and modem status may not be XON or XOFF then either.
    CHECK(rig.ioctl(sio::kLsrMstInsert, Bytes{0x11}).status == kInvalidParameter);
    CHECK(rig.ioctl(sio::kLsrMstInsert, Bytes{0xFF}).status == kOk && fake->opts.status_escape == 0xFF);
    CHECK(rig.ioctl(sio::kLsrMstInsert, Bytes{0}).status == kOk && fake->opts.status_escape == 0);
    // A driver without flow control: plain settings only, the others NOT_SUPPORTED and left as they were.
    fake->options_ok = false;
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x01, 0x40, 100, 200})).status == kOk);
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x09, 0x40, 100, 200})).status == 0xC00000BB);
    CHECK(rig.ioctl(sio::kGetHandflow).body == Bytes({16, 0, 0, 0}) + u32s({0x01, 0x40, 100, 200}));
    fake->options_ok = true;
    // --- DTR and RTS under the program's control
    CHECK(rig.ioctl(sio::kClrDtr).status == kOk && answer32(rig.ioctl(sio::kGetDtrRts)) == 2);
    CHECK(rig.ioctl(sio::kClrRts).status == kOk && answer32(rig.ioctl(sio::kGetDtrRts)) == 0);
    CHECK(rig.ioctl(sio::kSetDtr).status == kOk && rig.ioctl(sio::kSetRts).status == kOk && answer32(rig.ioctl(sio::kGetDtrRts)) == 3);
    // Handflow with DTR and RTS off drops them.
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x00, 0x00, 100, 200})).status == kOk && answer32(rig.ioctl(sio::kGetDtrRts)) == 0);
    // --- the modem status register
    fake->line_state |= hardware::SerialLines::kCts | hardware::SerialLines::kDsr | hardware::SerialLines::kCarrier;
    CHECK(answer32(rig.ioctl(sio::kGetModemStatus)) == 0xB0);
    fake->line_state = uint8_t(fake->line_state ^ (hardware::SerialLines::kCarrier | hardware::SerialLines::kRing));
    CHECK(answer32(rig.ioctl(sio::kGetModemStatus)) == 0x70);
    // --- timeouts
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0})).status == kInvalidParameter);
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({1, 2, 3, 4, 5})).status == kOk);
    CHECK(rig.ioctl(sio::kGetTimeouts).body == Bytes({20, 0, 0, 0}) + u32s({1, 2, 3, 4, 5}));
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({1, 2, 3, 4})).status == kBufferTooSmall && rig.ioctl(sio::kGetTimeouts, {}, 19).status == kBufferTooSmall);
    // --- break, XON / XOFF by hand
    CHECK(rig.ioctl(sio::kSetBreakOn).status == kOk && fake->brk && rig.ioctl(sio::kSetBreakOff).status == kOk && !fake->brk);
    CHECK(rig.ioctl(sio::kSetXoff).status == kOk && fake->held && rig.ioctl(sio::kSetXon).status == kOk && !fake->held);
    // --- properties: SERIAL_COMMPROP as serial.sys fills it
    d = rig.ioctl(sio::kGetProperties);
    CHECK(d.status == kOk && d.body.size() == 4 + 64 && get32(d.body.data()) == 64);
    if (d.body.size() == 68) {
      const uint8_t* p = &d.body[4];
      CHECK(get16(p) == 64 && get16(p + 2) == 2 && get32(p + 4) == 1 && get32(p + 20) == 0x10000000 && get32(p + 24) == 1);
      CHECK(get32(p + 28) == 0xFF && get32(p + 32) == 0x7F && (get32(p + 36) & 0x00060000) == 0x00060000 && get16(p + 40) == 0x0F);
      CHECK(get16(p + 42) == 0x1F07 && get32(p + 48) == 4096);
    }
    CHECK(rig.ioctl(sio::kGetProperties, {}, 63).status == kBufferTooSmall);
    // --- statistics
    fake->stats.bytes_received = 10, fake->stats.bytes_sent = 20, fake->stats.framing_errors = 1, fake->stats.overruns = 5, fake->stats.queue_overruns = 2,
    fake->stats.parity_errors = 3;
    CHECK(rig.ioctl(sio::kGetStats).body == Bytes({24, 0, 0, 0}) + u32s({10, 20, 1, 3, 2, 3}));
    CHECK(rig.ioctl(sio::kClearStats).status == kOk && rig.ioctl(sio::kGetStats).body == Bytes({24, 0, 0, 0}) + u32s({0, 0, 0, 0, 0, 0}));
    // --- the rest
    CHECK(answer32(rig.ioctl(sio::kConfigSize)) == 0);
    CHECK(rig.ioctl(sio::kSetQueueSize, u32s({8192, 4096})).status == kOk && fake->queue == 8192);
    CHECK(rig.ioctl(sio::kSetQueueSize, u32s({100, 100})).status == kOk && fake->queue == 8192);   // (never smaller)
    CHECK(answer32(rig.ioctl(sio::kGetModemControl)) == 0x0B && rig.ioctl(sio::kSetModemControl, u32s({0x03})).status == kOk && fake->mcr == 3);
    CHECK(rig.ioctl(sio::kSetFifoControl, u32s({0xC7})).status == kOk && fake->fcr == 0xC7);
    CHECK(rig.ioctl(sio::kResetDevice).status == kOk);
    CHECK(rig.ioctl(sio::kGetCommConfig).status == kInvalidDeviceRequest && rig.ioctl(sio::kSetCommConfig).status == kInvalidDeviceRequest);
    CHECK(rig.ioctl(0x001B0FFC).status == kInvalidDeviceRequest && rig.ioctl(0x00090028).status == kInvalidDeviceRequest);
    // --- query and set information
    {
      Bytes b;
      le32(b, 5), le32(b, 0), add(b, Bytes(24, 0));
      d = rig.answers.take(rig.send(5, b, rig.file));
      CHECK(d.status == kOk && d.body.size() == 4 + 22 && get32(d.body.data()) == 22);
      Bytes p;
      le32(p, 14), le32(p, 0), add(p, Bytes(24, 0));
      CHECK(rig.answers.take(rig.send(5, p, rig.file)).body == Bytes({8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
      Bytes q;
      le32(q, 4), le32(q, 0), add(q, Bytes(24, 0));
      CHECK(rig.answers.take(rig.send(5, q, rig.file)).status == kInvalidParameter);
      Bytes e;
      le32(e, 20), le32(e, 8), add(e, Bytes(24, 0)), le64(e, 0);
      CHECK(rig.answers.take(rig.send(6, e, rig.file)).status == kOk);
      Bytes f;
      le32(f, 4), le32(f, 36), add(f, Bytes(24, 0)), add(f, Bytes(36, 0));
      CHECK(rig.answers.take(rig.send(6, f, rig.file)).status == kInvalidParameter);
    }
    // --- a request on another handle
    CHECK(rig.answers.take(rig.send(3, u32s({4, 0, 0, 0, 0, 0, 0, 0}), rig.file + 7)).status == 0xC0000008);
    // --- close and open again: the settings stay, the wait mask does not
    CHECK(rig.ioctl(sio::kSetWaitMask, u32s({1})).status == kOk);
    CHECK(rig.close().status == kOk && !fake->opened && fake->closes == 1);
    CHECK(rig.create().status == kOk && fake->opened && fake->opens == 2 && fake->cfg.baud == 9600);
    CHECK(answer32(rig.ioctl(sio::kGetBaudRate)) == 9600 && answer32(rig.ioctl(sio::kGetWaitMask)) == 0);
    CHECK(rig.ioctl(sio::kGetTimeouts).body == Bytes({20, 0, 0, 0}) + u32s({1, 2, 3, 4, 5}));
    // A port that is gone: STATUS_NO_SUCH_DEVICE.
    CHECK(rig.close().status == kOk);
    fake->is_present = false;
    CHECK(rig.create().status == kNoSuchDevice);
    CHECK(rig.answers.done.empty());
  }
  CHECK(a.live == 0);
}

void test_serial_reads_writes() {
  TestAllocator a;
  {
    SerialRig rig(a);
    SharedPointer<FakeSerial> fake = serial_rig(rig);
    CHECK(rig.create().status == kOk);
    // --- no timeouts: a read waits until it has every byte
    uint32_t id = rig.read_id(4);
    CHECK(!rig.answers.has(id) && rig.port->busy());
    fake->receive({1, 2});
    rig.poll(5001);
    CHECK(!rig.answers.has(id));
    fake->receive({3, 4, 5});
    rig.poll(900000);
    CHECK(read_answer(rig.answers.take(id), kOk, {1, 2, 3, 4}));
    // --- MAXULONG, 0, 0: at once with what there is
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0xFFFFFFFF, 0, 0, 0, 0})).status == kOk);
    CHECK(read_answer(rig.answers.take(rig.read_id(10)), kOk, {5}));
    CHECK(read_answer(rig.answers.take(rig.read_id(10)), kOk, {}));
    // --- MAXULONG, MAXULONG, 100: the first byte, or STATUS_TIMEOUT after 100 ms
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0xFFFFFFFF, 0xFFFFFFFF, 100, 0, 0})).status == kOk);
    rig.now = 10000;
    id = rig.read_id(10);
    rig.poll(10050);
    CHECK(!rig.answers.has(id));
    fake->receive({9, 8});
    rig.poll(10060);
    CHECK(read_answer(rig.answers.take(id), kOk, {9, 8}));
    id = rig.read_id(10);
    rig.poll(10159);
    CHECK(!rig.answers.has(id));
    rig.poll(10160);
    CHECK(read_answer(rig.answers.take(id), kStatusTimeout, {}));
    // --- the total timeout: 10 ms a byte and 50
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0, 10, 50, 0, 0})).status == kOk);
    rig.now = 20000;
    id = rig.read_id(5);
    fake->receive({1, 2});
    rig.poll(20099);
    CHECK(!rig.answers.has(id));
    rig.poll(20100);
    CHECK(read_answer(rig.answers.take(id), kStatusTimeout, {1, 2}));
    // --- the interval timeout: from the first byte on, no gap longer than 20 ms
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({20, 0, 0, 0, 0})).status == kOk);
    rig.now = 30000;
    id = rig.read_id(5);
    rig.poll(90000);
    CHECK(!rig.answers.has(id));   // (no byte yet: no timer)
    fake->receive({7});
    rig.poll(90001);
    rig.poll(90021);
    CHECK(!rig.answers.has(id));
    fake->receive({6});
    rig.poll(90030);
    rig.poll(90050);
    CHECK(!rig.answers.has(id));
    rig.poll(90051);
    CHECK(read_answer(rig.answers.take(id), kStatusTimeout, {7, 6}));
    // Two reads queue: the second's timers start when it is served.
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0, 0, 100, 0, 0})).status == kOk);
    rig.now = 100000;
    const uint32_t r1 = rig.read_id(1), r2 = rig.read_id(1);
    rig.poll(100050);
    fake->receive({0x55});
    rig.poll(100060);
    CHECK(read_answer(rig.answers.take(r1), kOk, {0x55}) && !rig.answers.has(r2));
    rig.poll(100159);
    CHECK(!rig.answers.has(r2));
    rig.poll(100160);
    CHECK(read_answer(rig.answers.take(r2), kStatusTimeout, {}));
    CHECK(!rig.port->busy());

    // --- writes: done when the hardware has every byte
    Bytes data(100);
    for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(i);
    id = rig.write_id(data);
    CHECK(!rig.answers.has(id) && fake->txq.size() == 64);
    const uint32_t flush = rig.answers.take(rig.send(9, Bytes(32, 0), rig.file)).completion;   // (pending behind the write: no answer yet)
    CHECK(flush == 0);
    const uint32_t flush_id = rig.next - 1;
    fake->send(64);
    rig.poll(100200);
    CHECK(!rig.answers.has(id) && fake->txq.size() == 36);
    fake->send(36);
    rig.poll(100201);
    CHECK(write_answer(rig.answers.take(id), kOk, 100) && fake->wire == data);
    CHECK(rig.answers.take(flush_id).status == kOk);
    CHECK(rig.answers.take(rig.send(9, Bytes(32, 0), rig.file)).status == kOk);   // (nothing before it)
    // The write total timeout: 1 ms a byte and 10; what is still queued is not sent.
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0, 0, 0, 1, 10})).status == kOk);
    fake->wire.clear();
    rig.now = 200000;
    id = rig.write_id(data);
    fake->send(30);
    rig.poll(200109);
    CHECK(!rig.answers.has(id));
    rig.poll(200110);
    CHECK(write_answer(rig.answers.take(id), kStatusTimeout, 30) && fake->txq.empty() && fake->wire.size() == 30);
    // A zero-length read and write complete at once.
    CHECK(read_answer(rig.answers.take(rig.read_id(0)), kOk, {}) && write_answer(rig.answers.take(rig.write_id({})), kOk, 0));

    // --- immediate characters: pending until sent, one at a time, the write timeout for one byte
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0, 0, 0, 0, 0})).status == kOk);
    id = rig.ioctl_id(sio::kImmediateChar, {0x42});
    CHECK(!rig.answers.has(id) && fake->immediate == 0x42);
    CHECK(rig.ioctl(sio::kImmediateChar, {0x43}).status == kInvalidParameter);
    {
      Answers::Done d = rig.ioctl(sio::kGetCommStatus);
      CHECK(d.status == kOk && d.body.size() == 24 && d.body[4 + 17] == 1);   // WaitForImmediate
    }
    fake->send(1);
    rig.poll(200200);
    CHECK(rig.answers.take(id).status == kOk && fake->wire.back() == 0x42);
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0, 0, 0, 0, 10})).status == kOk);
    rig.now = 300000;
    id = rig.ioctl_id(sio::kImmediateChar, {0x44});
    rig.poll(300010);
    CHECK(rig.answers.take(id).status == kStatusTimeout);
    fake->immediate = -1;
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0, 0, 0, 0, 0})).status == kOk);

    // --- XOFF_COUNTER: the XOFF goes out, then it waits for the count, its timeout, or a write after it
    CHECK(rig.ioctl(sio::kXoffCounter, u32s({100, 0, 0x13})).status == kInvalidParameter);
    rig.now = 400000;
    fake->wire.clear();
    id = rig.ioctl_id(sio::kXoffCounter, u32s({100, 3, 0x13}));
    CHECK(!rig.answers.has(id));
    fake->send(1);
    CHECK(fake->wire == Bytes({0x13}));
    fake->receive({1, 2});
    rig.poll(400010);
    CHECK(!rig.answers.has(id));
    fake->receive({3});
    rig.poll(400020);
    CHECK(rig.answers.take(id).status == kOk);
    (void)rig.read_id(3);   // (takes the three bytes)
    rig.answers.done.clear();
    id = rig.ioctl_id(sio::kXoffCounter, u32s({50, 5, 0x13}));
    fake->send(1);
    rig.poll(400069);
    CHECK(!rig.answers.has(id));
    rig.poll(400070);
    CHECK(rig.answers.take(id).status == 0x4000000C);   // STATUS_SERIAL_COUNTER_TIMEOUT
    id = rig.ioctl_id(sio::kXoffCounter, u32s({0, 5, 0x13}));
    const uint32_t w = rig.write_id({0xAA});
    rig.poll(400100);
    CHECK(rig.answers.take(id).status == 0x40000008);   // STATUS_SERIAL_MORE_WRITES
    fake->send(8);
    rig.poll(400101);
    CHECK(write_answer(rig.answers.take(w), kOk, 1));

    // --- purge
    CHECK(rig.ioctl(sio::kPurge, u32s({0})).status == kInvalidParameter && rig.ioctl(sio::kPurge, u32s({0x10})).status == kInvalidParameter);
    id = rig.read_id(8);
    fake->receive({1, 2, 3});
    CHECK(rig.ioctl(sio::kPurge, u32s({2})).status == kOk);   // RXABORT
    {
      const Answers::Done cancelled = rig.answers.take(id);
      CHECK(read_answer(cancelled, kCancelled, {1, 2, 3}) || read_answer(cancelled, kCancelled, {}));
    }
    fake->receive({4, 5});
    CHECK(rig.ioctl(sio::kPurge, u32s({8})).status == kOk && fake->rx.empty());   // RXCLEAR
    fake->tx_room = 4;
    id = rig.write_id({1, 2, 3, 4, 5, 6});
    CHECK(rig.ioctl(sio::kPurge, u32s({1 | 4})).status == kOk);   // TXABORT | TXCLEAR
    CHECK(write_answer(rig.answers.take(id), kCancelled, 0) && fake->txq.empty());
    fake->tx_room = 64;

    // --- the comm status, and ERROR_ABORT
    fake->receive({1, 2, 3});
    fake->errors |= hardware::SerialError::kFraming;
    fake->holds = 1;
    fake->tx_room = 2;
    id = rig.write_id({1, 2, 3, 4, 5});
    Answers::Done d = rig.ioctl(sio::kGetCommStatus);
    CHECK(d.status == kOk && d.body.size() == 24 && get32(d.body.data()) == 20);
    if (d.body.size() == 24) CHECK(get32(&d.body[4]) == 2 && get32(&d.body[8]) == 1 && get32(&d.body[12]) == 3 && get32(&d.body[16]) == 5 && d.body[20] == 0);
    d = rig.ioctl(sio::kGetCommStatus);
    CHECK(get32(&d.body[4]) == 0);   // (read: cleared)
    CHECK(rig.ioctl(sio::kGetCommStatus, {}, 19).status == kBufferTooSmall);
    CHECK(rig.ioctl(sio::kPurge, u32s({1 | 2 | 4 | 8})).status == kOk && write_answer(rig.answers.take(id), kCancelled, 0));
    fake->tx_room = 64;
    CHECK(rig.ioctl(sio::kSetHandflow, u32s({0x80000001, 0x40, 100, 200})).status == kOk);
    id = rig.read_id(4);
    fake->errors |= hardware::SerialError::kParity;
    fake->events |= hardware::SerialEvent::kError;
    rig.poll(500000);
    CHECK(read_answer(rig.answers.take(id), kCancelled, {}));
    CHECK(read_answer(rig.answers.take(rig.read_id(4)), kCancelled, {}) && write_answer(rig.answers.take(rig.write_id({1})), kCancelled, 0));
    d = rig.ioctl(sio::kGetCommStatus);
    CHECK(get32(&d.body[4]) == 0x10);
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0xFFFFFFFF, 0, 0, 0, 0})).status == kOk);
    CHECK(read_answer(rig.answers.take(rig.read_id(4)), kOk, {}));   // (and works again)

    // --- the close: what is pending is cancelled, the port goes when the last bytes have
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({0, 0, 0, 0, 0})).status == kOk);
    fake->send(100);
    const uint32_t pending_read = rig.read_id(4);
    const uint32_t pending_immediate = rig.ioctl_id(sio::kImmediateChar, {0x41});
    const uint32_t pending_write = rig.write_id({1, 2, 3});
    CHECK(rig.close().status == kOk);
    CHECK(read_answer(rig.answers.take(pending_read), kCancelled, {}) && write_answer(rig.answers.take(pending_write), kCancelled, 0));
    CHECK(rig.answers.take(pending_immediate).status == kCancelled && fake->txq.empty());
    CHECK(fake->opened);   // (the byte the transmitter has: still going)
    rig.poll(600000);
    CHECK(fake->opened);
    fake->send(1);
    rig.poll(600001);
    CHECK(!fake->opened && fake->wire.back() == 0x41);
    // A transmitter that never empties: the port goes after kCloseDrainMs.
    CHECK(rig.create().status == kOk);
    (void)rig.ioctl_id(sio::kImmediateChar, {0x42});
    CHECK(rig.close().status == kOk);
    rig.answers.done.clear();
    rig.poll(700000);
    rig.poll(700000 + RedirectedSerialPort::kCloseDrainMs - 1);
    CHECK(fake->opened);
    rig.poll(700000 + RedirectedSerialPort::kCloseDrainMs);
    CHECK(!fake->opened);
    CHECK(rig.answers.done.empty());
  }
  CHECK(a.live == 0);
}

void test_serial_events() {
  TestAllocator a;
  for (int reported = 0; reported < 2; ++reported) {
    SerialRig rig(a);
    SharedPointer<FakeSerial> fake = serial_rig(rig);
    fake->events_reported = reported == 1;
    CHECK(rig.create().status == kOk);
    CHECK(rig.ioctl(sio::kWaitOnMask).status == kInvalidParameter);   // (no mask)
    CHECK(rig.ioctl(sio::kSetWaitMask, u32s({0x4000})).status == kInvalidParameter);
    CHECK(rig.ioctl(sio::kSetWaitMask, u32s({0x0001 | 0x0008 | 0x0004})).status == kOk);   // RXCHAR, CTS, TXEMPTY
    CHECK(answer32(rig.ioctl(sio::kGetWaitMask)) == 0x000D);
    uint32_t id = rig.ioctl_id(sio::kWaitOnMask, {});
    CHECK(!rig.answers.has(id) && rig.port->busy());
    CHECK(rig.ioctl(sio::kWaitOnMask).status == kInvalidParameter);   // (one at a time)
    fake->line_state |= hardware::SerialLines::kDsr;   // (not in the mask)
    fake->events |= hardware::SerialEvent::kDsr;
    rig.poll(6000);
    CHECK(!rig.answers.has(id));
    fake->receive({0x31});
    rig.poll(6001);
    Answers::Done d = rig.answers.take(id);
    CHECK(d.status == kOk && d.body == Bytes({4, 0, 0, 0, 1, 0, 0, 0}));
    // What happened before the wait answers it at once.
    fake->line_state ^= hardware::SerialLines::kCts;
    fake->events |= hardware::SerialEvent::kCts;
    rig.poll(6002);
    CHECK(answer32(rig.ioctl(sio::kWaitOnMask)) == 0x0008);
    // The last byte leaving: TXEMPTY.
    (void)rig.write_id({1, 2});
    rig.poll(6003);
    fake->send(2);
    rig.poll(6004);
    rig.answers.done.clear();
    CHECK(answer32(rig.ioctl(sio::kWaitOnMask)) == 0x0004);
    // A new mask ends a wait with no events.
    id = rig.ioctl_id(sio::kWaitOnMask, {});
    CHECK(rig.ioctl(sio::kSetWaitMask, u32s({0x0001})).status == kOk);
    d = rig.answers.take(id);
    CHECK(d.status == kOk && answer32(d) == 0);
    // The close ends one too.
    id = rig.ioctl_id(sio::kWaitOnMask, {});
    CHECK(rig.close().status == kOk && answer32(rig.answers.take(id)) == 0);
    CHECK(rig.answers.done.empty());
  }
  CHECK(a.live == 0);
}

// A parallel port driver for the tests.
struct FakeParallel final : hardware::IParallelPort {
  bool is_present = true, opened = false, feed = false;
  int resets = 0;
  std::deque<uint8_t> q;
  Bytes wire, reverse, device_id;
  size_t room = 64;
  uint8_t lines = hardware::ParallelStatus::kSelected;
  hardware::ParallelResult read_result = hardware::ParallelResult::Ok, id_result = hardware::ParallelResult::Ok;
  hardware::ParallelStatistics stats;
  const char* name() const override { return "LPT1"; }
  bool initialize() override { return true; }
  bool present() const override { return is_present; }
  void shutdown() override {}
  bool open() override { return opened ? false : (opened = true); }
  void close() override { opened = false; }
  bool is_open() const override { return opened; }
  uint32_t write(ConstByteView d) override {
    const size_t n = std::min<size_t>(d.size(), room > q.size() ? room - q.size() : 0);
    for (size_t i = 0; i < n; ++i) q.push_back(d[i]);
    return uint32_t(n);
  }
  uint32_t bytes_writable() const override { return uint32_t(room - q.size()); }
  bool transmit_pending() const override { return !q.empty(); }
  void discard_output() override { q.clear(); }
  void poll() override {}
  uint8_t status() const override { return lines; }
  void reset_peripheral() override { ++resets; }
  void set_auto_feed(bool on) override { feed = on; }
  bool auto_feed() const override { return feed; }
  hardware::ParallelResult read(ByteView out, uint32_t* got) override {
    *got = 0;
    if (read_result != hardware::ParallelResult::Ok) return read_result;
    while (*got < out.size() && *got < reverse.size()) out[*got] = reverse[*got], ++*got;
    reverse.erase(reverse.begin(), reverse.begin() + *got);
    return hardware::ParallelResult::Ok;
  }
  hardware::ParallelResult read_device_id(ByteBuffer* out) override {
    out->clear();
    if (id_result != hardware::ParallelResult::Ok) return id_result;
    return out->append(view(device_id)) ? hardware::ParallelResult::Ok : hardware::ParallelResult::OutOfMemory;
  }
  hardware::ParallelStatistics statistics() const override { return stats; }
  void take(size_t n) {
    while (n-- && !q.empty()) wire.push_back(q.front()), q.pop_front(), ++stats.bytes_sent;
  }
};

using ParallelRig = PortRig<RedirectedParallelPort>;
namespace pio = parallel_ioctl;

void test_parallel() {
  TestAllocator a;
  {
    ParallelRig rig(a);
    SharedPointer<FakeParallel> fake = SharedPointer<FakeParallel>::make(a);
    rig.port = UniquePointer<RedirectedParallelPort>::make(a, a, SharedPointer<hardware::IParallelPort>(fake), StringView("LPT1"), 0x50, rig.answers);
    CHECK(rig.create().status == kOk && fake->opened);
    const uint32_t first = rig.file;
    CHECK(rig.create().status == kAccessDenied);
    rig.file = first;
    // --- writes: done when the printer has taken every byte
    uint32_t id = rig.write_id(text("Hello, printer"));
    CHECK(!rig.answers.has(id) && rig.port->busy());
    fake->take(5);
    rig.poll(6000);
    CHECK(!rig.answers.has(id));
    fake->take(100);
    rig.poll(6001);
    CHECK(write_answer(rig.answers.take(id), kOk, 14) && fake->wire == text("Hello, printer"));
    // SERIAL_TIMEOUTS' write part: STATUS_IO_TIMEOUT with what went.
    CHECK(rig.ioctl(sio::kSetTimeouts, u32s({1, 2, 3, 0, 10})).status == kOk);
    CHECK(rig.ioctl(sio::kGetTimeouts).body == Bytes({20, 0, 0, 0}) + u32s({1, 2, 3, 0, 10}));
    fake->room = 4;
    rig.now = 7000;
    id = rig.write_id(text("0123456789"));
    fake->take(3);
    rig.poll(7009);
    CHECK(!rig.answers.has(id));
    rig.poll(7010);
    CHECK(write_answer(rig.answers.take(id), kIoTimeout, 3) && fake->q.empty());
    fake->room = 64;
    // --- the status
    Answers::Done d = rig.ioctl(pio::kQueryInformation);
    CHECK(d.status == kOk && d.body == Bytes({1, 0, 0, 0, 0x80}));
    fake->lines = hardware::ParallelStatus::kBusy | hardware::ParallelStatus::kError | hardware::ParallelStatus::kPaperOut;
    CHECK(rig.ioctl(pio::kQueryInformation).body == Bytes({1, 0, 0, 0, 0x40 | 0x08 | 0x04 | 0x10}));
    fake->lines = hardware::ParallelStatus::kSelected;
    CHECK(rig.ioctl(pio::kQueryInformation, {}, 0).status == kBufferTooSmall);
    CHECK(rig.ioctl(pio::kSetInformation, Bytes{0x01 | 0x02}).status == kOk && fake->resets == 1 && fake->feed);
    CHECK(rig.ioctl(pio::kQueryInformation).body == Bytes({1, 0, 0, 0, 0x80 | 0x02}));
    CHECK(rig.ioctl(pio::kSetInformation, Bytes{0x04}).status == kInvalidParameter && rig.ioctl(pio::kSetInformation, Bytes{}).status == kBufferTooSmall);
    CHECK(rig.ioctl(pio::kSetInformation, Bytes{0}).status == kOk && !fake->feed);
    // --- the IEEE 1284 Device ID
    fake->device_id = {0x00, 0x10};
    add(fake->device_id, text("MFG:ACME;MDL:X1;"));
    d = rig.ioctl(pio::kQueryDeviceId);
    Bytes expected = {17, 0, 0, 0};
    add(expected, text("MFG:ACME;MDL:X1;")), expected.push_back(0);
    CHECK(d.status == kOk && d.body == expected);
    CHECK(answer32(rig.ioctl(pio::kQueryDeviceIdSize)) == 17);
    d = rig.ioctl(pio::kQueryRawDeviceId);
    CHECK(d.status == kOk && d.body.size() == 4 + 19 && d.body[4] == 0 && d.body[5] == 0x10 && d.body.back() == 0);
    CHECK(rig.ioctl(pio::kQueryDeviceId, {}, 16).status == kBufferTooSmall);
    fake->id_result = hardware::ParallelResult::NotSupported;
    CHECK(rig.ioctl(pio::kQueryDeviceId).status == kInvalidDeviceRequest);
    fake->id_result = hardware::ParallelResult::Timeout;
    CHECK(rig.ioctl(pio::kQueryDeviceId).status == kIoTimeout);
    // --- modes
    CHECK(rig.ioctl(pio::kIeee1284GetMode).body == Bytes({4, 0, 0, 0, 0, 0, 1, 0}));
    CHECK(rig.ioctl(pio::kGetDeviceCaps).body == Bytes({4, 0, 0, 0, 4, 0, 3, 0}));
    CHECK(rig.ioctl(pio::kGetDefaultModes).body == Bytes({4, 0, 0, 0, 4, 0, 1, 0}));
    CHECK(rig.ioctl(pio::kIeee1284Negotiate, Bytes{0x04, 0, 0x02, 0}, 4).body == Bytes({4, 0, 0, 0, 4, 0, 2, 0}));
    CHECK(rig.ioctl(pio::kIeee1284Negotiate, Bytes{0x10, 0, 0, 0}, 4).status == kInvalidDeviceRequest);   // ECP: not this port
    CHECK(rig.ioctl(pio::kIeee1284GetMode).body == Bytes({4, 0, 0, 0, 4, 0, 2, 0}));
    // --- the reverse channel
    fake->reverse = text("ok");
    d = rig.answers.take(rig.read_id(10));
    CHECK(read_answer(d, kOk, text("ok")));
    fake->read_result = hardware::ParallelResult::NotSupported;
    CHECK(rig.answers.take(rig.read_id(10)).status == kInvalidDeviceRequest);
    // --- the rest
    CHECK(rig.ioctl(pio::kPing).status == kOk && rig.ioctl(pio::kIsPortFree).body == Bytes({1, 0, 0, 0, 1}));
    CHECK(rig.ioctl(pio::kQueryLocation).body == Bytes({5, 0, 0, 0, 'L', 'P', 'T', '1', 0}));
    CHECK(rig.ioctl(pio::kSetWriteAddress, Bytes{1}).status == kInvalidDeviceRequest && rig.ioctl(pio::kTest).status == kInvalidDeviceRequest);
    CHECK(rig.ioctl(pio::kEcpHostRecovery).status == kInvalidDeviceRequest);
    // --- close with a write pending, then a port that is gone
    fake->room = 2;
    id = rig.write_id(text("abcdef"));
    CHECK(rig.close().status == kOk && rig.answers.take(id).status == kCancelled && !fake->opened);
    fake->is_present = false;
    CHECK(rig.create().status == kNoSuchDevice);
    CHECK(rig.answers.done.empty());
  }
  CHECK(a.live == 0);
}

// Every request body of a port cut short and with bits flipped: no crash, no leak, an answer for each.
void test_ports_damage() {
  TestAllocator a;
  std::vector<std::pair<uint32_t, Bytes>> requests;
  auto control = [](uint32_t code, const Bytes& in) {
    Bytes b;
    le32(b, 256), le32(b, uint32_t(in.size())), le32(b, code), add(b, Bytes(20, 0)), add(b, in);
    return b;
  };
  {
    Bytes w;
    le32(w, 4), le64(w, 0), add(w, Bytes(20, 0)), add(w, {1, 2, 3, 4});
    requests.push_back({4, w});
    requests.push_back({3, u32s({4, 0, 0, 0, 0, 0, 0, 0})});
    requests.push_back({0x0E, control(sio::kSetHandflow, u32s({0x0A, 0x83, 100, 200}))});
    requests.push_back({0x0E, control(sio::kSetLineControl, {0, 0, 8})});
    requests.push_back({0x0E, control(sio::kSetChars, {0x1A, 0, 0, 0, 0x11, 0x13})});
    requests.push_back({0x0E, control(sio::kSetTimeouts, u32s({1, 2, 3, 4, 5}))});
    requests.push_back({0x0E, control(sio::kXoffCounter, u32s({10, 2, 0x13}))});
    requests.push_back({0x0E, control(sio::kSetWaitMask, u32s({0x1FF}))});
    requests.push_back({0x0E, control(sio::kPurge, u32s({15}))});
    requests.push_back({0x0E, control(pio::kIeee1284Negotiate, {4, 0, 2, 0})});
    requests.push_back({0x0E, control(pio::kSetInformation, {3})});
  }
  uint32_t seed = 1;
  for (const auto& [major, body] : requests) {
    damage(body, 64, seed++, [&](const Bytes& m) {
      {
        SerialRig rig(a);
        SharedPointer<FakeSerial> fake = serial_rig(rig);
        CHECK(rig.create().status == kOk);
        const size_t before = rig.answers.done.size();
        (void)rig.send(major, m, rig.file);
        fake->send(1000);
        fake->receive({1, 2, 3, 4});
        rig.poll(rig.now + 100000);
        CHECK(rig.answers.done.size() <= before + 1);
        (void)rig.close();
      }
      {
        ParallelRig rig(a);
        SharedPointer<FakeParallel> fake = SharedPointer<FakeParallel>::make(a);
        rig.port = UniquePointer<RedirectedParallelPort>::make(a, a, SharedPointer<hardware::IParallelPort>(fake), StringView("LPT1"), 0x50, rig.answers);
        CHECK(rig.create().status == kOk);
        (void)rig.send(major, m, rig.file);
        fake->take(1000);
        rig.poll(rig.now + 100000);
        (void)rig.close();
      }
    });
  }
  CHECK(a.live == 0);
}

// The ports through the device redirection channel: announced, routed, polled.
struct TwoPorts final : IRedirectedPorts {
  SharedPointer<hardware::ISerialPort> serial;
  SharedPointer<hardware::IParallelPort> parallel;
  uint32_t serial_port_count() override { return 1; }
  SharedPointer<hardware::ISerialPort> serial_port(uint32_t index) override { return index == 0 ? serial : SharedPointer<hardware::ISerialPort>(); }
  uint32_t parallel_port_count() override { return 1; }
  SharedPointer<hardware::IParallelPort> parallel_port(uint32_t index) override { return index == 0 ? parallel : SharedPointer<hardware::IParallelPort>(); }
};

void test_ports_channel(const std::string& tmp) {
  TestAllocator a;
  {
    DeviceRig rig(a, tmp);
    SharedPointer<FakeSerial> serial = SharedPointer<FakeSerial>::make(a);
    SharedPointer<FakeParallel> parallel = SharedPointer<FakeParallel>::make(a);
    TwoPorts ports;
    ports.serial = SharedPointer<hardware::ISerialPort>(serial);
    ports.parallel = SharedPointer<hardware::IParallelPort>(parallel);
    rig.devices->set_ports(&ports);
    CHECK(rig.devices->initialize());
    rig.devices->channel_joined(1004);
    rig.start();
    auto& sent = rig.host.sent;
    CHECK(sent.size() == 4);
    if (sent.size() == 4) {
      // The capability set has CAP_PORT_TYPE (version 1).
      const Bytes& caps = sent[2].second;
      bool port_cap = false;
      for (size_t i = 8; i + 8 <= caps.size();) {
        const uint32_t type = get16(&caps[i]), length = get16(&caps[i + 2]);
        if (type == 3) port_cap = length == 8 && get32(&caps[i + 4]) == 1;
        if (length < 8) break;
        i += length;
      }
      CHECK(get16(&caps[4]) == 4 && port_cap);
      // The device list: the drive, the printer, COM1 (id 0x40) and LPT1 (0x50).
      const Bytes& list = sent[3].second;
      CHECK(get32(&list[4]) == 4);
      const std::string all(list.begin(), list.end());
      const size_t com = all.find(std::string("COM1\0\0\0\0", 8)), lpt = all.find(std::string("LPT1\0\0\0\0", 8));
      CHECK(com != std::string::npos && lpt != std::string::npos);
      if (com != std::string::npos && lpt != std::string::npos) {
        CHECK(get32(&list[com - 8]) == 1 && get32(&list[com - 4]) == 0x40 && get32(&list[com + 8]) == 0);
        CHECK(get32(&list[lpt - 8]) == 2 && get32(&list[lpt - 4]) == 0x50 && get32(&list[lpt + 8]) == 0 && lpt + 12 == list.size());
      }
    }
    // A create on COM1, a read that waits, the byte, the poll.
    Bytes b;
    le32(b, 0xC0000000u), le64(b, 0), le32(b, 0), le32(b, 0), le32(b, 1), le32(b, 0), le32(b, 0);
    Completion c = rig.irp(0x40, 0, 0, 0, b);
    CHECK(c.status == 0 && c.device == 0x40 && serial->opened);
    const uint32_t file = DeviceRig::file_of(c);
    Bytes r;
    le32(r, 2), le64(r, 0), add(r, Bytes(20, 0));
    c = rig.irp(0x40, file, 3, 0, r, false);
    CHECK(rig.devices->ports_busy());
    serial->receive({'h', 'i'});
    const size_t before = sent.size();
    CHECK(rig.devices->poll(rig.host.now + 10));
    CHECK(sent.size() == before + 1);
    if (sent.size() == before + 1) {
      c = DeviceRig::parse(sent.back().second, 0);
      CHECK(c.device == 0x40 && c.status == 0 && c.body == Bytes({2, 0, 0, 0, 'h', 'i'}));
    }
    CHECK(!rig.devices->ports_busy());
    // LPT1 too; a device the server turned down gets no requests.
    c = rig.irp(0x50, 0, 0, 0, b);
    CHECK(c.status == 0 && parallel->opened);
    Bytes no;
    le32(no, 0x50), le32(no, 0xC0000001u);
    CHECK(rig.message(DeviceRig::core(0x6472, no)));
    CHECK(rig.irp(0x50, 0, 0, 0, b).status == kNoSuchDevice);
  }
  CHECK(a.live == 0);
}

// --- short names --------------------------------------------------------------------------------------------------------------------

struct NamesIn final : IShortNameFolder {
  std::set<std::string> names;   // upper case
  bool has_name(StringView name) override {
    std::string s(name.data(), name.size());
    for (char& c : s) c = char(toupper(uint8_t(c)));
    return names.count(s) != 0;
  }
};

std::string short_of(ShortNameTable& table, StringView folder, const std::string& name, IShortNameFolder& in) {
  FixedString<16> out;
  const ShortNameTable::Result r = table.short_name(folder, StringView(name.data(), name.size()), in, &out);
  if (r == ShortNameTable::Result::None) return "";
  if (r != ShortNameTable::Result::Ok) return "<failed>";
  return std::string(out.view().data(), out.view().size());
}

void test_short_names() {
  auto sv = [](const char* s) { return StringView(s); };
  // --- what is 8.3 already
  CHECK(is_short_name(sv("README.TXT")) && is_short_name(sv("readme.txt")) && is_short_name(sv("README")) && is_short_name(sv("A.B")));
  CHECK(is_short_name(sv("readme.TXT")) && is_short_name(sv("LONGFI~1.HTM")) && is_short_name(sv("12345678.123")));
  CHECK(!is_short_name(sv("ReadMe.txt")) && !is_short_name(sv("a.b.c")) && !is_short_name(sv("toolongname.txt")) && !is_short_name(sv("file.html")));
  CHECK(!is_short_name(sv("my file.txt")) && !is_short_name(sv("a+b.txt")) && !is_short_name(sv(".profile")) && !is_short_name(sv("")));
  CHECK(!is_short_name(sv("name.")) && !is_short_name(sv("[x].txt")) && !is_short_name(sv("caf\xc3\xa9.txt")) && !is_short_name(sv(".")));
  // --- RtlGenerate8dot3Name's checksum (worked through by hand from its definition)
  CHECK(short_name_checksum(sv("")) == 0 && short_name_checksum(sv("a")) == 0x61 && short_name_checksum(sv("ab")) == 0x6162);
  CHECK(short_name_checksum(sv("abc")) == 0x93B1);
  // --- the candidates
  FixedString<16> c;
  auto cand = [&](const char* name, uint32_t attempt) {
    if (!short_name_candidate(StringView(name), attempt, &c)) return std::string("<none>");
    return std::string(c.view().data(), c.view().size());
  };
  CHECK(cand("Long File Name.html", 1) == "LONGFI~1.HTM" && cand("Long File Name.html", 4) == "LONGFI~4.HTM");
  char hex[8];
  snprintf(hex, sizeof hex, "%04X", short_name_checksum(sv("Long File Name.html")));
  CHECK(cand("Long File Name.html", 5) == std::string("LO") + hex + "~1.HTM" && cand("Long File Name.html", 13) == std::string("LO") + hex + "~9.HTM");
  CHECK(cand("Long File Name.html", 14) == std::string("LO") + std::string(hex, 3) + "~10.HTM");
  CHECK(cand("Long File Name.html", 4 + 999999 - 4).size() == 12);
  CHECK(cand("Long File Name.html", 1000000) == "<none>" && cand("x", 0) == "<none>");
  CHECK(cand(".profile", 1) == "PROFIL~1" && cand("a.b.c.d", 1) == "ABC~1.D" && cand("my file", 1) == "MYFILE~1");
  CHECK(cand("caf\xc3\xa9 au lait.text", 1) == "CAF_AU~1.TEX" && cand("a+b=c;d.txt", 1) == "A_B_C_~1.TXT");
  CHECK(cand("x.tar.gz", 1) == "XTAR~1.GZ" && cand("...", 1) == "<none>" && cand("  .txt", 1) == "TXT~1");
  CHECK(cand("ab.html", 7) == std::string("AB") + [&] { snprintf(hex, sizeof hex, "%04X", short_name_checksum(sv("ab.html"))); return std::string(hex); }() + "~3.HTM");
  // --- the table: kept for the session, never given twice, collisions avoided
  TestAllocator a;
  {
    ShortNameTable table(a);
    NamesIn folder;
    folder.names = {"LONGFI~3.HTM", "OTHER.TXT"};
    CHECK(short_of(table, sv("/D"), "README.TXT", folder) == "");
    CHECK(short_of(table, sv("/D"), "Long File Name.html", folder) == "LONGFI~1.HTM");
    CHECK(short_of(table, sv("/D"), "Long File Name 2.html", folder) == "LONGFI~2.HTM");
    CHECK(short_of(table, sv("/D"), "Long File Name.html", folder) == "LONGFI~1.HTM");      // (stable)
    CHECK(short_of(table, sv("/d"), "LONG FILE NAME.HTML", folder) == "LONGFI~1.HTM");      // (without regard to case)
    CHECK(short_of(table, sv("/D"), "Long File Name 3.html", folder) == "LONGFI~4.HTM");    // (~3 is a file's name)
    const std::string fifth = short_of(table, sv("/D"), "Long File Name 4.html", folder);
    snprintf(hex, sizeof hex, "%04X", short_name_checksum(sv("Long File Name 4.html")));
    CHECK(fifth == std::string("LO") + hex + "~1.HTM");
    CHECK(short_of(table, sv("/E"), "Long File Name 2.html", folder) == "LONGFI~1.HTM");    // (another folder)
    String found(a);
    CHECK(table.long_name(sv("/D"), sv("longfi~2.htm"), &found) && found.view().equals("Long File Name 2.html"));
    CHECK(table.long_name(sv("/E"), sv("LONGFI~1.HTM"), &found) && found.view().equals("Long File Name 2.html"));
    CHECK(!table.long_name(sv("/D"), sv("LONGFI~3.HTM"), &found) && !table.long_name(sv("/F"), sv("LONGFI~1.HTM"), &found));
    // Many names alike: every one its own, every one 8.3.
    std::set<std::string> seen;
    bool all_ok = true;
    for (int i = 0; i < 2000; ++i) {
      const std::string s = short_of(table, sv("/many"), "Quarterly report " + std::to_string(i) + ".docx", folder);
      all_ok &= is_short_name(StringView(s.data(), s.size())) && seen.insert(s).second;
    }
    CHECK(all_ok && seen.size() == 2000 && table.count() == 2000 + 5);
  }
  CHECK(a.live == 0);
}

// --- the drive on a file system that keeps attributes and reports changes -------------------------------------------------------------

void test_drive_ram() {
  TestAllocator a;
  {
    filesystem::RamFileSystem ram(a);
    CHECK(ram.create_directory("/Desktop") == filesystem::Status::Ok);
    DeviceRig rig(a, "/nonexistent", ram);
    CHECK(rig.devices->initialize());
    rig.devices->channel_joined(1004);
    rig.start();
    rig.host.sent.clear();
    const uint32_t rw = kGenericRead | kGenericWrite | kDelete | kWriteAttributes | kReadAttributes;
    // --- hidden and system are kept; archive for a new file
    Completion c = rig.create("\\secret.txt", rw, 2, 0x40, 7, 0x02 | 0x04);
    CHECK(c.status == 0);
    const uint32_t secret = DeviceRig::file_of(c);
    filesystem::DirectoryEntry e;
    CHECK(ram.stat("/Desktop/secret.txt", &e) == filesystem::Status::Ok && e.windows_attributes_known &&
          (e.windows_attributes & 0x27) == (0x02 | 0x04 | 0x20));
    c = rig.query(5, secret, 35);
    CHECK(c.status == 0 && c.body.size() == 12 && get32(&c.body[4]) == (0x02 | 0x04 | 0x20));
    // FileBasicInformation: hidden only (and read-only), then normal.
    Bytes basic(32, 0);
    le32(basic, 0x02 | 0x01);
    basic.resize(40, 0);
    CHECK(rig.set(secret, 4, basic).status == 0);
    CHECK(ram.stat("/Desktop/secret.txt", &e) == filesystem::Status::Ok && (e.windows_attributes & 0x27) == 0x02 && e.read_only);
    Bytes normal(32, 0);
    le32(normal, 0x80);
    normal.resize(40, 0);
    CHECK(rig.set(secret, 4, normal).status == 0);
    CHECK(ram.stat("/Desktop/secret.txt", &e) == filesystem::Status::Ok && (e.windows_attributes & 0x27) == 0 && !e.read_only);
    Bytes offline(32, 0);
    le32(offline, 0x1000);
    offline.resize(40, 0);
    CHECK(rig.set(secret, 4, offline).status == ntstatus::kNotSupported);
    // Overwriting a hidden file asks for hidden again (NTFS's rule).
    Bytes hidden(32, 0);
    le32(hidden, 0x02);
    hidden.resize(40, 0);
    CHECK(rig.set(secret, 4, hidden).status == 0 && rig.close(secret).status == 0);
    CHECK(rig.create("\\secret.txt", rw, 5 /* FILE_OVERWRITE_IF */, 0x40).status == ntstatus::kAccessDenied);
    c = rig.create("\\secret.txt", rw, 5, 0x40, 7, 0x02);
    CHECK(c.status == 0 && rig.close(DeviceRig::file_of(c)).status == 0);
    // --- short names: in the listing, as FileAlternateNameInformation, and as a path
    for (const char* name : {"\\Quarterly Report.docx", "\\Quarterly Results.xlsx", "\\notes.txt"}) {
      c = rig.create(name, rw, 2, 0x40);
      CHECK(c.status == 0 && rig.close(DeviceRig::file_of(c)).status == 0);
    }
    c = rig.create("\\", kReadAttributes, 1, 1);
    const uint32_t root = DeviceRig::file_of(c);
    std::map<std::string, std::string> shorts;
    for (int i = 0; i < 10; ++i) {
      c = rig.directory(root, 3, i == 0, "\\*");
      if (c.status != 0) break;
      const uint8_t* p = c.body.data() + 4;
      shorts[from_utf16(p + 94, get32(p + 60))] = from_utf16(p + 70, p[68]);
    }
    // (QUARTE~1.DOC and QUARTE~1.XLS are two names: both are ~1)
    CHECK(shorts.size() == 4 && shorts["Quarterly Report.docx"] == "QUARTE~1.DOC" && shorts["Quarterly Results.xlsx"] == "QUARTE~1.XLS");
    CHECK(shorts["notes.txt"] == "" && shorts["secret.txt"] == "");
    c = rig.create("\\QUARTE~1.XLS", kGenericRead, 1, 0x40);
    CHECK(c.status == 0);
    const uint32_t results = DeviceRig::file_of(c);
    c = rig.query(5, results, 21);
    CHECK(c.status == 0 && c.body.size() == 4 + 4 + 24 && from_utf16(&c.body[8], get32(&c.body[4])) == "QUARTE~1.XLS");
    c = rig.create("\\notes.txt", kGenericRead, 1, 0x40);
    CHECK(rig.query(5, DeviceRig::file_of(c), 21).status == ntstatus::kObjectNameNotFound && rig.close(DeviceRig::file_of(c)).status == 0);
    CHECK(rig.close(results).status == 0);
    // A short name that was never listed: made the way Windows makes them, found all the same (a fresh drive, a fresh session).
    {
      DeviceRig other(a, "/nonexistent", ram);
      CHECK(other.devices->initialize());
      other.devices->channel_joined(1004);
      other.start();
      c = other.create("\\quarte~1.doc", kGenericRead, 1, 0x40);
      CHECK(c.status == 0 && other.close(DeviceRig::file_of(c)).status == 0);
      CHECK(other.create("\\QUARTE~9.DOC", kGenericRead, 1, 0x40).status == ntstatus::kObjectNameNotFound);
    }
    // --- change notifications as they happen
    Bytes notify;
    notify.push_back(1), le32(notify, 0x01 | 0x02 | 0x10), add(notify, Bytes(27, 0));
    c = rig.irp(1, root, 0x0C, 2, notify, false);
    const uint32_t watch_id = rig.next_completion - 1;
    CHECK(rig.devices->drive()->watching() && rig.devices->drive()->notify_poll_ms() == RedirectedDrive::kWatchPollMs);
    CHECK(ram.create_directory("/Desktop/sub") == filesystem::Status::Ok);
    {
      UniquePointer<filesystem::IFile> f;
      CHECK(ram.open_file("/Desktop/sub/made here.txt", filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok);
    }
    CHECK(ram.rename("/Desktop/notes.txt", "/Desktop/old notes.txt") == filesystem::Status::Ok);
    const size_t before = rig.host.sent.size();
    CHECK(rig.devices->poll(rig.host.now + 1));
    CHECK(rig.host.sent.size() == before + 1);
    if (rig.host.sent.size() == before + 1) {
      c = DeviceRig::parse(rig.host.sent.back().second, watch_id);
      CHECK(c.valid && c.status == 0 && c.body.size() >= 4 && get32(c.body.data()) == c.body.size() - 4);
      std::vector<std::pair<uint32_t, std::string>> got;
      for (size_t at = 4; at + 12 <= c.body.size();) {
        const uint8_t* n = &c.body[at];
        got.push_back({get32(n + 4), from_utf16(n + 12, get32(n + 8))});
        if (!get32(n)) break;
        at += get32(n);
      }
      CHECK(got == (std::vector<std::pair<uint32_t, std::string>>{{1, "sub"}, {1, "sub\\made here.txt"}, {4, "notes.txt"}, {5, "old notes.txt"}}));
    }
    // Between two requests the changes wait for the next one.
    CHECK(ram.remove("/Desktop/old notes.txt") == filesystem::Status::Ok);
    c = rig.irp(1, root, 0x0C, 2, notify, true);
    CHECK(c.status == 0 && c.body.size() >= 16 && get32(&c.body[4 + 4]) == 2 && from_utf16(&c.body[4 + 12], get32(&c.body[4 + 8])) == "old notes.txt");
    // A change it does not watch for (attributes) is not told; more than fits: STATUS_NOTIFY_ENUM_DIR.
    Bytes names_only;
    names_only.push_back(1), le32(names_only, 0x01 | 0x02), add(names_only, Bytes(27, 0));
    (void)rig.irp(1, root, 0x0C, 2, names_only, false);
    const uint32_t flood_id = rig.next_completion - 1;
    filesystem::MetadataChange hide;
    hide.set_windows_attributes = true, hide.windows_attributes = 0x02;
    CHECK(ram.set_metadata("/Desktop/sub", hide) == filesystem::Status::Ok);
    const size_t quiet = rig.host.sent.size();
    CHECK(rig.devices->poll(rig.host.now + 2) && rig.host.sent.size() == quiet);
    for (int i = 0; i < 300; ++i) {
      UniquePointer<filesystem::IFile> f;
      CHECK(ram.open_file(StringView(("/Desktop/sub/file number " + std::to_string(i) + ".txt").c_str()), filesystem::OpenMode::CreateTruncate, &f) ==
            filesystem::Status::Ok);
    }
    CHECK(rig.devices->poll(rig.host.now + 3) && rig.host.sent.size() == quiet + 1);
    c = DeviceRig::parse(rig.host.sent.back().second, flood_id);
    CHECK(c.valid && c.status == ntstatus::kNotifyEnumDir);
    // The close: a pending request ends with STATUS_NOTIFY_CLEANUP, the watch goes (a change after it reaches nobody).
    (void)rig.irp(1, root, 0x0C, 2, notify, false);
    const uint32_t last_id = rig.next_completion - 1;
    rig.host.sent.clear();
    CHECK(rig.close(root).status == 0);
    bool cleanup = false;
    for (const auto& m : rig.host.sent) cleanup |= DeviceRig::parse(m.second, last_id).status == ntstatus::kNotifyCleanup;
    CHECK(cleanup && !rig.devices->drive()->watching());
    CHECK(ram.create_directory("/Desktop/after") == filesystem::Status::Ok);
    // Damage: notify and query requests cut short and with bits flipped.
    c = rig.create("\\", kReadAttributes, 1, 1);
    const uint32_t again = DeviceRig::file_of(c);
    damage(notify, 32, 77, [&](const Bytes& m) {
      Bytes msg;
      le32(msg, 1), le32(msg, again), le32(msg, rig.next_completion++), le32(msg, 0x0C), le32(msg, 2);
      add(msg, m);
      (void)rig.message(DeviceRig::core(0x4952, msg));
    });
    Bytes alt;
    le32(alt, 21), le32(alt, 0), add(alt, Bytes(24, 0));
    damage(alt, 32, 78, [&](const Bytes& m) {
      Bytes msg;
      le32(msg, 1), le32(msg, again), le32(msg, rig.next_completion++), le32(msg, 5), le32(msg, 0);
      add(msg, m);
      (void)rig.message(DeviceRig::core(0x4952, msg));
    });
    CHECK(rig.close(again).status == 0);
  }
  CHECK(a.live == 0);
}

// --- Easy Print: MS-RDPEXPS on "TSVCTKT" and "XPSRD", and XPS jobs on rdpdr (MS-RDPEPC) ------------------------------------------------

// What the client sent on the dynamic channel `id` since host.sent[from]: its messages (reassembled) and whether it closed the channel.
struct DvcOut {
  std::vector<Bytes> messages;
  bool closed = false;
};
DvcOut dvc_out(const FakeHost& host, size_t from, uint32_t id) {
  DvcOut o;
  Bytes partial;
  uint32_t total = 0;
  bool in_message = false;
  for (size_t i = from; i < host.sent.size(); ++i) {
    const Bytes& p = host.sent[i].second;
    if (p.empty()) continue;
    const uint8_t cmd = p[0] >> 4, sp = (p[0] >> 2) & 3, cb = p[0] & 3;
    size_t at = 1;
    bool bad = false;
    auto field = [&](uint8_t code) -> uint32_t {
      const size_t n = code == 0 ? 1 : code == 1 ? 2 : 4;
      if (at + n > p.size()) {
        bad = true;
        return 0;
      }
      uint32_t v = 0;
      for (size_t k = 0; k < n; ++k) v |= uint32_t(p[at + k]) << (8 * k);
      at += n;
      return v;
    };
    if (cmd != 2 && cmd != 3 && cmd != 4) continue;
    if (field(cb) != id || bad) continue;
    if (cmd == 4) {
      o.closed = true;
      continue;
    }
    if (cmd == 2) {
      total = field(sp);
      partial.assign(p.begin() + long(at), p.end());
      in_message = partial.size() < total;
      if (!in_message) o.messages.push_back(partial);
      continue;
    }
    if (in_message) {
      partial.insert(partial.end(), p.begin() + long(at), p.end());
      if (partial.size() >= total) o.messages.push_back(partial), in_message = false;
      continue;
    }
    o.messages.emplace_back(p.begin() + long(at), p.end());
  }
  return o;
}

Bytes exps_header(uint32_t interface_id, uint32_t message_id, uint32_t function) {
  Bytes m;
  le32(m, interface_id), le32(m, message_id), le32(m, function);
  return m;
}
Bytes xml_doc(const std::string& xml) {
  Bytes m;
  le32(m, uint32_t(xml.size()));
  add(m, text(xml));
  return m;
}
Bytes blob(const Bytes& b) {
  Bytes m;
  le32(m, uint32_t(b.size()));
  add(m, b);
  return m;
}

std::string ps_ticket(const std::string& body) {
  return "<psf:PrintTicket xmlns:psf=\"http://schemas.microsoft.com/windows/2003/08/printing/printschemaframework\" "
         "xmlns:psk=\"http://schemas.microsoft.com/windows/2003/08/printing/printschemakeywords\" "
         "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\" version=\"1\">" +
         body + "</psf:PrintTicket>";
}
const std::string kLetterLandscapeThree = ps_ticket(
    "<psf:Feature name=\"psk:PageMediaSize\"><psf:Option name=\"psk:NorthAmericaLetter\"/></psf:Feature>"
    "<psf:Feature name=\"psk:PageOrientation\"><psf:Option name=\"psk:Landscape\"/></psf:Feature>"
    "<psf:ParameterInit name=\"psk:JobCopiesAllDocuments\"><psf:Value xsi:type=\"xsd:integer\">3</psf:Value></psf:ParameterInit>");

std::string as_text(const Bytes& b, size_t from = 0) { return from <= b.size() ? std::string(b.begin() + long(from), b.end()) : std::string(); }

// An XPS package of one Letter page with a black square, and the job ticket `ticket_xml` (the package helpers of tests/XpsTest.cpp, in short).
std::string xps_package(TestAllocator& a, const std::string& ticket_xml) {
  const std::string ns = "http://schemas.microsoft.com/xps/2005/06";
  std::map<std::string, std::string> parts;
  parts["[Content_Types].xml"] =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?><Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
      "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
      "<Default Extension=\"fdseq\" ContentType=\"application/vnd.ms-package.xps-fixeddocumentsequence+xml\"/>"
      "<Default Extension=\"fdoc\" ContentType=\"application/vnd.ms-package.xps-fixeddocument+xml\"/>"
      "<Default Extension=\"fpage\" ContentType=\"application/vnd.ms-package.xps-fixedpage+xml\"/>"
      "<Default Extension=\"xml\" ContentType=\"application/xml\"/></Types>";
  parts["_rels/.rels"] = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"R0\" Type=\"" +
                         ns + "/fixedrepresentation\" Target=\"/FixedDocumentSequence.fdseq\"/></Relationships>";
  parts["FixedDocumentSequence.fdseq"] = "<FixedDocumentSequence xmlns=\"" + ns + "\"><DocumentReference Source=\"Documents/1/FixedDocument.fdoc\"/></FixedDocumentSequence>";
  parts["Documents/1/FixedDocument.fdoc"] = "<FixedDocument xmlns=\"" + ns + "\"><PageContent Source=\"Pages/1.fpage\" Width=\"816\" Height=\"1056\"/></FixedDocument>";
  parts["Documents/1/Pages/1.fpage"] = "<FixedPage xmlns=\"" + ns + "\" Width=\"816\" Height=\"1056\"><Path Data=\"M 96,96 L 192,96 192,192 96,192 Z\" Fill=\"#000000\"/></FixedPage>";
  if (!ticket_xml.empty()) {
    parts["JobTicket.xml"] = ticket_xml;
    parts["_rels/FixedDocumentSequence.fdseq.rels"] = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"J\" Type=\"" +
                                                      ns + "/printticket\" Target=\"/JobTicket.xml\"/></Relationships>";
  }
  ByteBuffer out(a);
  {
    media::ZipWriter zip(a, &out, 6);
    for (auto& [name, data] : parts) CHECK(zip.add(StringView(name.data(), name.size()), ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size())));
    CHECK(zip.finish());
  }
  return std::string(reinterpret_cast<const char*>(out.view().data()), out.size());
}

// rdpdr with one printer offered for XPS, and the dynamic channels with Easy Print listening.
struct EasyRig {
  TestAllocator& a;
  FakeHost host;
  Printers printers;
  FakePrinter* printer = nullptr;
  document::xps::EasyPrintDriver driver;
  PrintPrompts prompts;
  UniquePointer<RdpDevices> devices;
  UniquePointer<DynamicChannels> dvc;
  UniquePointer<XpsPrinting> xps;
  uint32_t next_completion = 1;

  explicit EasyRig(TestAllocator& alloc, bool with_prompts = true, bool pcl = false, bool easy = true) : a(alloc), host(alloc), driver(alloc) {
    SharedPointer<FakePrinter> p = SharedPointer<FakePrinter>::make(a);
    printer = p.get();
    printer->printer_info.languages = uint8_t(1u << uint8_t(pcl ? hardware::PrinterLanguage::Pcl : hardware::PrinterLanguage::PostScript));
    printer->printer_info.duplex = true;
    printer->printer_info.max_dpi = 1200;
    printer->printer_info.paper_sizes = (1u << uint8_t(hardware::PaperSize::A4)) | (1u << uint8_t(hardware::PaperSize::Letter));
    printers.the_printer = SharedPointer<hardware::IPrinter>(p);
    devices = UniquePointer<RdpDevices>::make(a, a, host, nullptr, StringView("/Desktop"), &printers, StringView("PC-7"));
    if (easy) devices->set_easy_print(&driver);
    CHECK(devices->initialize());
    devices->channel_joined(1004);
    dvc = UniquePointer<DynamicChannels>::make(a, a, host);
    CHECK(dvc->initialize());
    if (easy) {
      xps = UniquePointer<XpsPrinting>::make(a, a, host, *devices, driver, with_prompts ? &prompts : nullptr);
      CHECK(dvc->add_listener(XpsPrinting::kTicketName, *xps) && dvc->add_listener(XpsPrinting::kDriverName, *xps));
    }
    dvc->channel_joined(1005);
    CHECK(dvc->channel_message(view(caps_pdu(3))));
  }
  ~EasyRig() {
    dvc = UniquePointer<DynamicChannels>();   // (first: closing its channels tells the listener)
    xps = UniquePointer<XpsPrinting>();
    devices = UniquePointer<RdpDevices>();
  }
  bool open(uint32_t id, const char* name) {
    const size_t before = host.sent.size();
    if (!dvc->channel_message(view(create_pdu(id, name)))) return false;
    return host.sent.size() == before + 1 && host.sent.back().second == Bytes({0x10, uint8_t(id), 0, 0, 0, 0});
  }
  // One message from the server; what the client sent back on the channel.
  DvcOut ask(uint32_t id, const Bytes& m) {
    const size_t before = host.sent.size();
    CHECK(dvc->channel_message(view(data_pdu(3, id, m))));
    return dvc_out(host, before, id);
  }
  Bytes one(uint32_t id, const Bytes& m) {
    DvcOut o = ask(id, m);
    CHECK(o.messages.size() == 1 && !o.closed);
    return o.messages.empty() ? Bytes() : o.messages[0];
  }
  bool rdpdr(uint16_t component, uint16_t packet, const Bytes& body) {
    Bytes m;
    le16(m, component), le16(m, packet);
    add(m, body);
    return devices->channel_message(view(m));
  }
  // The announce sequence; the device list announced.
  Bytes start() {
    Bytes announce;
    le16(announce, 1), le16(announce, 0x000D), le32(announce, 0x2A);
    CHECK(rdpdr(0x4472, 0x496E, announce));
    Bytes caps;
    le16(caps, 1), le16(caps, 0);
    le16(caps, 1), le16(caps, 44), le32(caps, 2), add(caps, Bytes(36, 0));
    CHECK(rdpdr(0x4472, 0x5350, caps));
    Bytes confirm;
    le16(confirm, 1), le16(confirm, 0x000C), le32(confirm, 0x2A);
    CHECK(rdpdr(0x4472, 0x4343, confirm));
    const size_t before = host.sent.size();
    CHECK(rdpdr(0x4472, 0x554C, {}));
    Bytes list;
    for (size_t i = before; i < host.sent.size(); ++i)
      if (host.sent[i].first == 1004 && host.sent[i].second.size() >= 4 && get16(&host.sent[i].second[2]) == 0x4441) list = host.sent[i].second;
    Bytes reply;
    le32(reply, 2), le32(reply, 0);
    CHECK(rdpdr(0x4472, 0x6472, reply));
    return list;
  }
  Completion irp(uint32_t file, uint32_t major, const Bytes& body) {
    const size_t before = host.sent.size();
    Bytes m;
    le32(m, 2), le32(m, file), le32(m, next_completion), le32(m, major), le32(m, 0);
    add(m, body);
    const uint32_t id = next_completion++;
    CHECK(rdpdr(0x4472, 0x4952, m));
    if (host.sent.size() == before) return Completion();
    return DeviceRig::parse(host.sent.back().second, id);
  }
  // A whole job: create, writes of at most 1600 bytes, close; the close's status.
  uint32_t job(const std::string& data) {
    const Completion c = irp(0, 0, Bytes(32, 0));
    CHECK(c.valid && c.status == 0);
    const uint32_t file = DeviceRig::file_of(c);
    for (size_t at = 0; at < data.size(); at += 1600) {
      const std::string piece = data.substr(at, 1600);
      Bytes b;
      le32(b, uint32_t(piece.size())), le64(b, at), add(b, Bytes(20, 0)), add(b, text(piece));
      const Completion w = irp(file, 4, b);
      CHECK(w.valid && w.status == 0);
    }
    return irp(file, 2, Bytes(32, 0)).status;
  }
  Bytes using_xps(uint32_t printer_id) {
    Bytes b;
    le32(b, printer_id), le32(b, 0);
    return b;
  }
};

uint32_t field32(const Bytes& m, size_t at) { return at + 4 <= m.size() ? get32(&m[at]) : 0xDEADBEEF; }
uint32_t field16(const Bytes& m, size_t at) { return at + 2 <= m.size() ? get16(&m[at]) : 0xDEAD; }

// The DEVMODE a Print Ticket to Devmode answer carries.
Bytes devmode_of_ticket(EasyRig& rig, uint32_t channel, const std::string& ticket_xml, const Bytes& devmode_in = {}) {
  Bytes m = exps_header(0, 40, exps::kTicketToDevmode);
  add(m, xml_doc(ticket_xml));
  add(m, blob(devmode_in));
  const Bytes r = rig.one(channel, m);
  const uint32_t size = field32(r, 8);
  if (size > r.size() || 12 + size + 4 != r.size()) return {};
  return Bytes(r.begin() + 12, r.begin() + 12 + long(size));
}

void test_easy_print_announce(TestAllocator& a) {
  {
    EasyRig rig(a);
    const Bytes list = rig.start();
    // DR_DEVICELIST_ANNOUNCE: count, then DeviceType 4, DeviceId 2, "PRN1", DeviceDataLength, and the printer's Flags first.
    CHECK(field32(list, 4) == 1 && field32(list, 8) == 4 && field32(list, 12) == 2 && std::string(list.begin() + 16, list.begin() + 20) == "PRN1");
    CHECK(field32(list, 28) == (0x02 | 0x10));   // RDPDR_PRINTER_ANNOUNCE_FLAG_DEFAULTPRINTER | XPSFORMAT
    CHECK(rig.devices->offers_xps() && !rig.devices->xps_mode(2));
    CHECK(rig.devices->xps_printer(2) == rig.printer && rig.devices->xps_printer(3) == nullptr);
  }
  {
    EasyRig rig(a, true, false, false);   // no Easy Print driver: a PostScript printer only
    const Bytes list = rig.start();
    CHECK(field32(list, 28) == 0x02 && !rig.devices->offers_xps() && rig.devices->xps_printer(2) == nullptr);
    // DR_PRN_USING_XPS is passed over: jobs stay what the printer reads.
    CHECK(rig.rdpdr(0x5052, 0x5543, rig.using_xps(2)) && !rig.devices->xps_mode(2));
    CHECK(rig.job("%!PS-Adobe-3.0\nshowpage\n") == 0 && rig.printer->jobs.size() == 1 && as_text(rig.printer->jobs[0]) == "%!PS-Adobe-3.0\nshowpage\n");
  }
  {   // The channel set: Easy Print's listeners and the XPS flag only with a driver in the environment and printers shared.
    document::xps::EasyPrintDriver driver(a);
    Printers printers;
    SharedPointer<FakePrinter> p = SharedPointer<FakePrinter>::make(a);
    printers.the_printer = SharedPointer<hardware::IPrinter>(p);
    for (int with_driver = 0; with_driver < 2; ++with_driver) {
      FakeHost host(a);
      SessionEnvironment env;
      env.printers = &printers;
      env.easy_print = with_driver ? &driver : nullptr;
      SessionSettings settings;
      settings.printers = true;
      RdpChannelSet set(a, host, env, settings);
      CHECK(set.initialize());
      CHECK((set.xps() != nullptr) == bool(with_driver) && set.devices() && set.devices()->offers_xps() == bool(with_driver));
    }
  }
}

void test_easy_print_ticket(TestAllocator& a) {
  EasyRig rig(a);
  rig.start();
  CHECK(rig.open(20, XpsPrinting::kTicketName));
  CHECK(rig.xps->channel_count() == 1);
  const Bytes ns = utf16("http://schemas.theorycraftos.org/printing/2026/driver", true);
  {   // GET_SUPPORTED_VERSIONS_REQ: version 1; an unknown printer: none.
    Bytes m = exps_header(0, 7, exps::kGetSupportedVersions);
    le32(m, 2);
    Bytes want;
    le32(want, 0), le32(want, 7), le32(want, 1), le32(want, 1), le32(want, 0);
    CHECK(rig.one(20, m) == want);
    Bytes m2 = exps_header(0, 8, exps::kGetSupportedVersions);
    le32(m2, 99);
    Bytes want2;
    le32(want2, 0), le32(want2, 8), le32(want2, 0), le32(want2, 0x80070709);
    CHECK(rig.one(20, m2) == want2);
  }
  {   // Before the bind: no printer.
    Bytes want;
    le32(want, 0), le32(want, 9), want.push_back(1), le32(want, 0x80070006);
    CHECK(rig.one(20, exps_header(0, 9, exps::kQueryDeviceNamespace)) == want);
    Bytes caps = rig.one(20, exps_header(0, 10, exps::kPrintCaps));
    CHECK(caps.size() == 13 && caps[8] == 1 && field32(caps, 9) == 0x80070006);
  }
  {   // BIND_PRINTER_REQ: a version that is not 1, then version 1: NOSNAPSHOT, no DEVMODE flags, the driver's namespace.
    Bytes m = exps_header(0, 11, exps::kBindPrinter);
    le32(m, 2), le32(m, 2);
    Bytes want;
    le32(want, 0), le32(want, 11), le32(want, 0), le32(want, 0), le32(want, 0), le32(want, 0x80040001);
    CHECK(rig.one(20, m) == want);
    Bytes m2 = exps_header(0, 12, exps::kBindPrinter);
    le32(m2, 2), le32(m2, 1);
    Bytes want2;
    le32(want2, 0), le32(want2, 12), le32(want2, 1), le32(want2, 0), le32(want2, 1), add(want2, ns), le32(want2, 0);
    CHECK(rig.one(20, m2) == want2);
  }
  {   // QUERY_DEV_NS_REQ.
    Bytes want;
    le32(want, 0), le32(want, 13), want.push_back(0), add(want, ns), le32(want, 0);
    CHECK(rig.one(20, exps_header(0, 13, exps::kQueryDeviceNamespace)) == want);
  }
  {   // PRINT_CAPS_REQ: the printer's papers, two-sided printing, its resolutions, the copies; the XML_DOCUMENT's size is the document's.
    const Bytes r = rig.one(20, exps_header(0, 14, exps::kPrintCaps));
    CHECK(r.size() > 17 && r[8] == 0 && field32(r, 9) == r.size() - 17 && field32(r, r.size() - 4) == 0);
    const std::string xml = as_text(Bytes(r.begin() + 13, r.end() - 4));
    CHECK(xml.find("<psf:PrintCapabilities") != std::string::npos && xml.find("</psf:PrintCapabilities>") != std::string::npos);
    CHECK(xml.find("psk:ISOA4") != std::string::npos && xml.find("psk:NorthAmericaLetter") != std::string::npos && xml.find("psk:ISOA5") == std::string::npos);
    CHECK(xml.find("psk:JobDuplexAllDocumentsContiguously") != std::string::npos && xml.find("psk:TwoSidedShortEdge") != std::string::npos);
    CHECK(xml.find("tcos:Resolution1200") != std::string::npos && xml.find("psk:Color\"") == std::string::npos);
    CHECK(xml.find("psk:JobCopiesAllDocuments") != std::string::npos && xml.find(">999<") != std::string::npos);
    CHECK(xml.find("<psf:Value xsi:type=\"xsd:integer\">210000</psf:Value>") != std::string::npos);   // A4's width, in micrometres
  }
  {   // PRINT_CAPS_FROM_PRINT_TKT_REQ: the imageable area of landscape Letter.
    Bytes m = exps_header(0, 15, exps::kPrintCapsFromTicket);
    add(m, xml_doc(kLetterLandscapeThree));
    const Bytes r = rig.one(20, m);
    const std::string xml = as_text(r);
    CHECK(r.size() > 17 && r[8] == 0 && xml.find("psk:ImageableSizeWidth\"><psf:Value xsi:type=\"xsd:integer\">279400<") != std::string::npos);
  }
  {   // VALIDATE_PRINT_TKT_REQ: colour on a printer without it is resolved; what the printer can do is no conflict; a document that is not a ticket.
    Bytes m = exps_header(0, 16, exps::kValidateTicket);
    add(m, xml_doc(ps_ticket("<psf:Feature name=\"psk:PageOutputColor\"><psf:Option name=\"psk:Color\"/></psf:Feature>")));
    Bytes r = rig.one(20, m);
    CHECK(r.size() > 17 && r[8] == 0 && field32(r, r.size() - 4) == 0x00040002 && as_text(r).find("psk:Grayscale") != std::string::npos);
    Bytes m2 = exps_header(0, 17, exps::kValidateTicket);
    add(m2, xml_doc(kLetterLandscapeThree));
    r = rig.one(20, m2);
    const std::string xml = as_text(r);
    CHECK(r.size() > 17 && field32(r, r.size() - 4) == 0x00040001 && xml.find("psk:NorthAmericaLetter") != std::string::npos &&
          xml.find("psk:Landscape") != std::string::npos && xml.find("JobCopiesAllDocuments\"><psf:Value xsi:type=\"xsd:integer\">3<") != std::string::npos);
    Bytes m3 = exps_header(0, 18, exps::kValidateTicket);
    add(m3, xml_doc("not a ticket"));
    Bytes want;
    le32(want, 0), le32(want, 18), want.push_back(1), le32(want, 0x80040003);
    CHECK(rig.one(20, m3) == want);
    // In UTF-16 with its byte order mark.
    Bytes wide = {0xFF, 0xFE};
    add(wide, utf16(kLetterLandscapeThree));
    Bytes m4 = exps_header(0, 19, exps::kValidateTicket);
    add(m4, blob(wide));
    r = rig.one(20, m4);
    CHECK(r.size() > 17 && field32(r, r.size() - 4) == 0x00040001 && as_text(r).find("psk:NorthAmericaLetter") != std::string::npos);
  }
  Bytes devmode;
  {   // PRINT_TKT_TO_DEVMODE_REQ: a DEVMODEW of 220 bytes with this driver's 8 after it.
    devmode = devmode_of_ticket(rig, 20, kLetterLandscapeThree);
    CHECK(devmode.size() == 228);
    if (devmode.size() == 228) {
      CHECK(from_utf16(&devmode[0], 64) == "Office Laser");
      CHECK(field16(devmode, 64) == 0x0401 && field16(devmode, 68) == 220 && field16(devmode, 70) == 8);
      const uint32_t fields = field32(devmode, 72);
      CHECK((fields & 0x1) && (fields & 0x2) && (fields & 0x100) && (fields & 0x1000) && (fields & 0x10000) && (fields & 0x2000) && !(fields & 0x800));
      CHECK(field16(devmode, 76) == 2 && field16(devmode, 78) == 1 && field16(devmode, 80) == 2794 && field16(devmode, 82) == 2159);
      CHECK(field16(devmode, 86) == 3 && field16(devmode, 88) == 7 && field16(devmode, 94) == 1 && field16(devmode, 92) == 1);
      CHECK(from_utf16(&devmode[102], 64) == "Letter" && field32(devmode, 220) == 0x50584354);
    }
  }
  {   // DEVMODE_TO_PRINT_TKT_REQ: the DEVMODE back to a ticket; with copies changed in the DEVMODE.
    Bytes changed = devmode;
    if (changed.size() > 87) changed[86] = 9, changed[87] = 0;
    Bytes m = exps_header(0, 20, exps::kDevmodeToTicket);
    add(m, blob(changed));
    add(m, xml_doc(""));
    const Bytes r = rig.one(20, m);
    const std::string xml = as_text(r);
    CHECK(r.size() > 17 && r[8] == 0 && field32(r, r.size() - 4) == 0 && xml.find("psk:NorthAmericaLetter") != std::string::npos &&
          xml.find("psk:Landscape") != std::string::npos && xml.find("JobCopiesAllDocuments\"><psf:Value xsi:type=\"xsd:integer\">9<") != std::string::npos);
    // A DEVMODE that is not one.
    Bytes m2 = exps_header(0, 21, exps::kDevmodeToTicket);
    add(m2, blob(Bytes(40, 0)));
    add(m2, xml_doc(""));
    Bytes want;
    le32(want, 0), le32(want, 21), want.push_back(1), le32(want, 0x80070057);
    CHECK(rig.one(20, m2) == want);
  }
  {   // The ticket over the DEVMODE given: the DEVMODE's settings stay where the ticket says nothing.
    const Bytes again = devmode_of_ticket(rig, 20, ps_ticket("<psf:Feature name=\"psk:PageMediaSize\"><psf:Option name=\"psk:ISOA4\"/></psf:Feature>"), devmode);
    CHECK(again.size() == 228 && field16(again, 78) == 9 && field16(again, 76) == 2 && field16(again, 86) == 3);
  }
  {   // A function of a later version: the header alone. A Query Interface: the failure QI_RSP.
    Bytes want;
    le32(want, 0), le32(want, 22);
    CHECK(rig.one(20, exps_header(0, 22, 0x1FF)) == want);
    Bytes qi = exps_header(0, 23, exps::kQueryInterface);
    add(qi, Bytes(16, 0xAB));
    Bytes want2;
    le32(want2, 0), le32(want2, 23);
    CHECK(rig.one(20, qi) == want2);
  }
  {   // A message on an interface the server never gave: the channel is closed.
    DvcOut o = rig.ask(20, exps_header(5, 24, exps::kPrintCaps));
    CHECK(o.messages.empty() && o.closed && rig.xps->channel_count() == 0);
  }
  {   // The main interface released: no reply; anything after it closes the channel.
    CHECK(rig.open(25, XpsPrinting::kTicketName));
    DvcOut o = rig.ask(25, exps_header(0, 1, exps::kRelease));
    CHECK(o.messages.empty() && !o.closed);
    o = rig.ask(25, exps_header(0, 2, exps::kPrintCaps));
    CHECK(o.messages.empty() && o.closed);
  }
  {   // A payload that does not parse closes the channel.
    CHECK(rig.open(26, XpsPrinting::kTicketName));
    Bytes m = exps_header(0, 3, exps::kValidateTicket);
    le32(m, 1000);
    add(m, text("<short"));
    DvcOut o = rig.ask(26, m);
    CHECK(o.messages.empty() && o.closed);
  }
}

// The DOC_PROPERTIES-style requests.
Bytes doc_properties(uint32_t message, uint32_t mode, const Bytes& devmode, uint32_t out_size, uint32_t function = exps::kDocProperties, uint32_t callback = 0) {
  Bytes m = exps_header(0, message, function);
  le32(m, mode), le64(m, 0x701FA);
  add(m, blob(devmode));
  le32(m, out_size);
  if (function == exps::kAsyncDocProperties) le32(m, 1), le32(m, callback);
  return m;
}
Bytes printer_properties(uint32_t message, uint32_t flags, uint32_t callback) {
  Bytes m = exps_header(0, message, exps::kAsyncPrinterProperties);
  le32(m, flags), le64(m, 0x210116), le32(m, 1), le32(m, callback);
  return m;
}

void test_easy_print_driver(TestAllocator& a) {
  EasyRig rig(a);
  rig.start();
  {   // Anything before INIT_PRINTER_REQ is ignored and the channel closed.
    CHECK(rig.open(30, XpsPrinting::kDriverName));
    DvcOut o = rig.ask(30, exps_header(0, 1, exps::kGetAllDevCaps));
    CHECK(o.messages.empty() && o.closed);
  }
  CHECK(rig.open(31, XpsPrinting::kDriverName));
  {   // INIT_PRINTER_REQ: an unknown printer, then printer 2.
    Bytes m = exps_header(0, 1, exps::kInitPrinter);
    le32(m, 77);
    Bytes want;
    le32(want, 0), le32(want, 1), le32(want, 0x80070709);
    CHECK(rig.one(31, m) == want);
    DvcOut o = rig.ask(31, exps_header(0, 2, exps::kGetAllDevCaps));   // (still not opened)
    CHECK(o.closed);
    CHECK(rig.open(31, XpsPrinting::kDriverName));
    Bytes m2 = exps_header(0, 3, exps::kInitPrinter);
    le32(m2, 2);
    Bytes want2;
    le32(want2, 0), le32(want2, 3), le32(want2, 0);
    CHECK(rig.one(31, m2) == want2);
  }
  {   // GET_ALL_DEV_CAPS_RSP: indices 0 to 35, each with numBytes twice.
    const Bytes r = rig.one(31, exps_header(0, 4, exps::kGetAllDevCaps));
    CHECK(field32(r, 8) == 36);
    size_t at = 12;
    std::vector<uint32_t> values;
    std::vector<Bytes> data;
    for (uint32_t i = 0; i < 36 && at + 12 <= r.size(); ++i) {
      values.push_back(field32(r, at));
      CHECK(field32(r, at + 4) == 0);
      const uint32_t n = field16(r, at + 8);
      CHECK(at + 10 + n + 2 <= r.size());
      data.emplace_back(r.begin() + long(at + 10), r.begin() + long(std::min(r.size(), at + 10 + n)));
      CHECK(field16(r, at + 10 + n) == n);
      at += 12 + n;
    }
    CHECK(values.size() == 36 && at + 4 == r.size() && field32(r, at) == 0);
    if (values.size() == 36) {
      CHECK(values[0] == 0xFFFFFFFF);
      CHECK((values[1] & 0x1F0F) == 0x170F && !(values[1] & 0x800));                            // DC_FIELDS (duplex, no colour)
      CHECK(values[2] == 2 && data[2] == Bytes({9, 0, 1, 0}));                                    // DC_PAPERS: A4, Letter
      CHECK(values[3] == 2 && field32(data[3], 0) == 2100 && field32(data[3], 4) == 2970);        // DC_PAPERSIZE, tenths of a millimetre
      CHECK(values[4] == ((2794u << 16) | 2100) && values[5] == ((2970u << 16) | 2159));         // DC_MINEXTENT, DC_MAXEXTENT
      CHECK(values[6] == 4 && data[6].size() == 8 && field16(data[6], 0) == 7);                   // DC_BINS: auto first
      CHECK(values[7] == 1 && values[8] == 220 && values[9] == 8 && values[10] == 0x401);        // DC_DUPLEX, DC_SIZE, DC_EXTRA, DC_VERSION
      CHECK(values[12] == 4 && data[12].size() == 4 * 48 && from_utf16(data[12].data(), 48) == "Automatically Select");
      CHECK(values[13] == 3 && field32(data[13], 16) == 1200);                                   // DC_ENUMRESOLUTIONS: 300, 600, 1200
      CHECK(values[14] == 0 && values[15] == 1 && values[17] == 90 && values[18] == 999);
      CHECK(values[16] == 2 && data[16].size() == 256 && from_utf16(&data[16][128], 128) == "Letter");   // DC_PAPERNAMES
      CHECK(values[19] == 0xFFFFFFFF && values[20] == 0xFFFFFFFF && values[21] == 0xFFFFFFFF && values[23] == 0xFFFFFFFF && values[24] == 0xFFFFFFFF);
      CHECK(values[22] == 0 && values[25] == 1 && from_utf16(data[25].data(), 64) == "PostScript");
      CHECK(values[30] == 0 && values[32] == 0 && values[33] == 1 && data[33] == Bytes({1, 0, 0, 0}) && values[34] == 0 && values[35] == 0);
    }
  }
  {   // GET_DEVICE_CAP_REQ: the count alone, the papers, a buffer too small.
    auto cap = [&](uint16_t index, uint32_t size) {
      Bytes m = exps_header(0, 5, exps::kGetDeviceCap);
      add(m, blob({}));
      le16(m, index), le32(m, size);
      return rig.one(31, m);
    };
    Bytes want;
    le32(want, 0), le32(want, 5), le32(want, 2), le32(want, 0), le32(want, 0);
    CHECK(cap(2, 0) == want);
    Bytes want2;
    le32(want2, 0), le32(want2, 5), le32(want2, 2), le32(want2, 4), add(want2, {9, 0, 1, 0}), le32(want2, 0);
    CHECK(cap(2, 100) == want2);
    Bytes want3;
    le32(want3, 0), le32(want3, 5), le32(want3, 0xFFFFFFFF), le32(want3, 0), le32(want3, 0x8007007A);
    CHECK(cap(2, 2) == want3);
    const Bytes names = cap(16, 1000);
    CHECK(field32(names, 8) == 2 && field32(names, 12) == 256 && from_utf16(&names[16], 64) == "A4");
  }
  {   // CONVERT_DEVMODE_REQ: CDM_DRIVER_DEFAULT without room (as 4: the example), then with; CDM_CONVERT351; a mode that is none.
    auto convert = [&](uint32_t mode, const Bytes& in, const Bytes& out_format, uint32_t provided) {
      Bytes m = exps_header(0, 6, exps::kConvertDevmode);
      le32(m, mode);
      add(m, blob(in));
      add(m, blob(out_format));
      le32(m, provided);
      return rig.one(31, m);
    };
    Bytes want;
    le32(want, 0), le32(want, 6), le32(want, 0), le32(want, 228), le32(want, 0), le32(want, 0x7A), le32(want, 0);
    CHECK(convert(4, {}, {}, 0) == want);
    Bytes r = convert(4, {}, {}, 4096);
    CHECK(field32(r, 8) == 228 && r.size() == 12 + 228 + 16 && field32(r, 240) == 228 && field32(r, 244) == 1 && field32(r, 248) == 0 && field32(r, 252) == 0);
    const Bytes defaults(r.begin() + 12, r.begin() + 240);
    CHECK(field16(defaults, 78) == 9 && field16(defaults, 86) == 1 && field16(defaults, 90) == 600);   // A4, one copy, the native resolution
    r = convert(2, defaults, {}, 4096);
    CHECK(field32(r, 8) == 188 && field16(r, 12 + 64) == 0x320 && field16(r, 12 + 68) == 188 && field16(r, 12 + 70) == 0);
    Bytes fmt = defaults;   // CDM_CONVERT to a 0x400 DEVMODE without a private part
    fmt[64] = 0x00, fmt[65] = 0x04, fmt[68] = 212, fmt[69] = 0, fmt[70] = 0;
    r = convert(1, defaults, fmt, 4096);
    CHECK(field32(r, 8) == 212 && field16(r, 12 + 64) == 0x400 && field16(r, 12 + 68) == 212);
    r = convert(9, {}, {}, 4096);
    CHECK(field32(r, 8) == 0 && field32(r, 12) == 0 && field32(r, 16) == 0 && field32(r, 20) == 87 && field32(r, 24) == 0);
  }
  Bytes four_copies;
  {   // DOC_PROPERTIES_REQ: fMode 0 gives the size; DM_IN_BUFFER | DM_OUT_BUFFER merges the DEVMODE given; too little room.
    Bytes want;
    le32(want, 0), le32(want, 7), le32(want, 228), le32(want, 0x7A), le32(want, 0), le32(want, 0);
    CHECK(rig.one(31, doc_properties(7, 0, {}, 0)) == want);
    Bytes want_fit;
    le32(want_fit, 0), le32(want_fit, 7), le32(want_fit, 228), le32(want_fit, 0), le32(want_fit, 0), le32(want_fit, 0);
    CHECK(rig.one(31, doc_properties(7, 0, {}, 228)) == want_fit);
    // A foreign DEVMODE: the public members it names (dmFields: copies, duplex vertical), nothing of its private part.
    Bytes foreign(220 + 16, 0);
    foreign[64] = 0x01, foreign[65] = 0x04, foreign[66] = 0x34, foreign[68] = 220, foreign[70] = 16;
    foreign[72] = 0x00, foreign[73] = 0x11;   // DM_COPIES | DM_DUPLEX
    foreign[86] = 4, foreign[94] = 2;
    const Bytes r = rig.one(31, doc_properties(8, 2 | 8, foreign, 4096));
    CHECK(field32(r, 8) == 1 && field32(r, 12) == 0 && field32(r, 16) == 228 && r.size() == 20 + 228 + 4 && field32(r, r.size() - 4) == 0);
    four_copies.assign(r.begin() + 20, r.begin() + 248);
    CHECK(field16(four_copies, 86) == 4 && field16(four_copies, 94) == 2 && field16(four_copies, 78) == 9);
    Bytes small;
    le32(small, 0), le32(small, 9), le32(small, 0xFFFFFFFF), le32(small, 0x7A), le32(small, 0), le32(small, 0);
    CHECK(rig.one(31, doc_properties(9, 2 | 8, foreign, 100)) == small);
    // Not a DEVMODE: -1 with ERROR_INVALID_PARAMETER.
    Bytes bad;
    le32(bad, 0), le32(bad, 10), le32(bad, 0xFFFFFFFF), le32(bad, 87), le32(bad, 0), le32(bad, 0);
    CHECK(rig.one(31, doc_properties(10, 2 | 8, Bytes(30, 1), 4096)) == bad);
  }
  {   // ASYNC_DOC_PROPS_REQ (fMode 0x4E, as 4: the example): S_OK, the dialog shows the DEVMODE's settings, OK with 7 copies goes back in
      // DOC_PROPS_CALLBACK_REQ on the callback interface; the server's answer, then this end releases the interface.
    Bytes ok;
    le32(ok, 0), le32(ok, 11), le32(ok, 0);
    CHECK(rig.one(31, doc_properties(11, 0x4E, four_copies, 0x100000, exps::kAsyncDocProperties, 1)) == ok);
    PrintPrompts::Prompt p;
    CHECK(rig.prompts.take_shown(&p) && p.kind == PrintPrompts::Kind::Document && p.settings.copies == 4 && p.settings.duplex == hardware::Duplex::LongEdge &&
          std::string(p.printer_name) == "Office Laser" && p.window == 0x701FA);
    CHECK(!rig.prompts.take_shown(&p));
    // A second document dialog while this one is open: busy, and its callback released.
    DvcOut busy = rig.ask(31, doc_properties(12, 0x4E, four_copies, 0x100000, exps::kAsyncDocProperties, 2));
    CHECK(busy.messages.size() == 2 && field32(busy.messages[0], 8) == 0x800700AA && busy.messages[1] == exps_header(2, 0, exps::kRelease));
    // MOVE_DOC_PROPERTIES_REQ: the dialog moves.
    Bytes move = exps_header(0, 13, exps::kMoveDocProperties);
    le32(move, 100), le32(move, 200);
    Bytes moved;
    le32(moved, 0), le32(moved, 13), le32(moved, 0);
    CHECK(rig.one(31, move) == moved);
    bool withdrawn = false, was_moved = false;
    int32_t x = 0, y = 0;
    CHECK(rig.prompts.take_change(p.id, &withdrawn, &was_moved, &x, &y) && !withdrawn && was_moved && x == 100 && y == 200);
    document::xps::DriverSettings answer = p.settings;
    answer.copies = 7;
    rig.prompts.answer(p.id, true, answer);
    size_t before = rig.host.sent.size();
    CHECK(rig.xps->poll(*rig.dvc, rig.host.now));
    DvcOut o = dvc_out(rig.host, before, 31);
    CHECK(o.messages.size() == 1);
    if (o.messages.size() == 1) {
      const Bytes& c = o.messages[0];
      CHECK(field32(c, 0) == 1 && field32(c, 8) == 0x100 && field32(c, 12) == 1 && field32(c, 16) == 0 && field32(c, 20) == 228 && c.size() == 24 + 228);
      CHECK(field16(c, 24 + 86) == 7);
      Bytes reply;
      le32(reply, 1), le32(reply, field32(c, 4)), le32(reply, 0);
      o = rig.ask(31, reply);
      CHECK(o.messages.size() == 1 && o.messages[0] == exps_header(1, 0, exps::kRelease));
    }
    CHECK(rig.xps->ui_count() == 0 && rig.prompts.open_count() == 0);
    // The released callback is no interface any more.
    Bytes stray;
    le32(stray, 1), le32(stray, 0), le32(stray, 0);
    o = rig.ask(31, stray);
    CHECK(o.closed);
    CHECK(rig.open(31, XpsPrinting::kDriverName));
    Bytes init = exps_header(0, 1, exps::kInitPrinter);
    le32(init, 2);
    (void)rig.one(31, init);
  }
  {   // Cancelled by the server (4: the cancelled sequence): the callback with IDCANCEL, its answer, the cancel's answer, the release.
    CHECK(field32(rig.one(31, doc_properties(14, 0x4E, four_copies, 0x100000, exps::kAsyncDocProperties, 1)), 8) == 0);
    PrintPrompts::Prompt p;
    CHECK(rig.prompts.take_shown(&p));
    DvcOut o = rig.ask(31, exps_header(0, 15, exps::kCancelAsyncDocProperties));
    CHECK(o.messages.size() == 1 && field32(o.messages[0], 0) == 1 && field32(o.messages[0], 8) == 0x100 && field32(o.messages[0], 12) == 2);
    bool withdrawn = false, moved = false;
    int32_t x = 0, y = 0;
    CHECK(rig.prompts.take_change(p.id, &withdrawn, &moved, &x, &y) && withdrawn);
    rig.prompts.answer(p.id, true, p.settings);   // (the interface closes it; the answer counts as cancelled)
    Bytes reply;
    le32(reply, 1), le32(reply, o.messages.empty() ? 0 : field32(o.messages[0], 4)), le32(reply, 0);
    o = rig.ask(31, reply);
    Bytes cancelled;
    le32(cancelled, 0), le32(cancelled, 15), le32(cancelled, 0);
    CHECK(o.messages.size() == 2 && o.messages[0] == cancelled && o.messages[1] == exps_header(1, 0, exps::kRelease));
    CHECK(rig.xps->ui_count() == 0);
    rig.prompts.clear();
    CHECK(rig.prompts.open_count() == 0);
    // Nothing open: the cancel is answered at once.
    CHECK(rig.one(31, exps_header(0, 16, exps::kCancelAsyncPrinterProperties)) == ([] {
            Bytes b;
            le32(b, 0), le32(b, 16), le32(b, 0);
            return b;
          }()));
  }
  {   // ASYNC_PRINTER_PROPS_REQ: the printer's properties, without permission (read only); closed: PRINTER_PROPS_CALLBACK_REQ, TRUE.
    Bytes ok;
    le32(ok, 0), le32(ok, 17), le32(ok, 0);
    CHECK(rig.one(31, printer_properties(17, 1, 3)) == ok);
    PrintPrompts::Prompt p;
    CHECK(rig.prompts.take_shown(&p) && p.kind == PrintPrompts::Kind::Printer && p.read_only);
    rig.prompts.answer(p.id, true, p.settings);
    const size_t before = rig.host.sent.size();
    CHECK(rig.xps->poll(*rig.dvc, rig.host.now));
    DvcOut o = dvc_out(rig.host, before, 31);
    CHECK(o.messages.size() == 1 && o.messages[0].size() == 20 && field32(o.messages[0], 0) == 3 && field32(o.messages[0], 8) == 0x100 &&
          field32(o.messages[0], 12) == 1 && field32(o.messages[0], 16) == 0);
    // A reply with a MessageId of no request of this end is taken as the server's request on that interface: not supported.
    Bytes wrong;
    le32(wrong, 3), le32(wrong, 999), le32(wrong, 0);
    Bytes header_only;
    le32(header_only, 3), le32(header_only, 999);
    CHECK(rig.one(31, wrong) == header_only);
    Bytes reply;
    le32(reply, 3), le32(reply, o.messages.empty() ? 0 : field32(o.messages[0], 4)), le32(reply, 0);
    o = rig.ask(31, reply);
    CHECK(o.messages.size() == 1 && o.messages[0] == exps_header(3, 0, exps::kRelease));
  }
  {   // The server releases the callback while the dialog is open: the dialog is withdrawn and nothing calls back.
    CHECK(field32(rig.one(31, printer_properties(18, 0, 4)), 8) == 0);
    PrintPrompts::Prompt p;
    CHECK(rig.prompts.take_shown(&p) && !p.read_only);
    DvcOut o = rig.ask(31, exps_header(4, 0, exps::kRelease));
    CHECK(o.messages.empty() && !o.closed && rig.xps->ui_count() == 0);
    bool withdrawn = false, moved = false;
    int32_t x = 0, y = 0;
    CHECK(rig.prompts.take_change(p.id, &withdrawn, &moved, &x, &y) && withdrawn);
    rig.prompts.answer(p.id, false, p.settings);
    rig.prompts.clear();
  }
  {   // Async without DM_IN_PROMPT: no dialog, the callback at once.
    DvcOut o = rig.ask(31, doc_properties(19, 2 | 8, four_copies, 4096, exps::kAsyncDocProperties, 5));
    CHECK(o.messages.size() == 2 && field32(o.messages[0], 8) == 0 && field32(o.messages[1], 0) == 5 && field32(o.messages[1], 12) == 1 &&
          field32(o.messages[1], 20) == 228);
    Bytes reply;
    le32(reply, 5), le32(reply, o.messages.size() == 2 ? field32(o.messages[1], 4) : 0), le32(reply, 0);
    o = rig.ask(31, reply);
    CHECK(o.messages.size() == 1 && o.messages[0] == exps_header(5, 0, exps::kRelease));
  }
  {   // DOC_PROPERTIES_REQ with DM_IN_PROMPT: answered when the user is done (cancelled here: IDCANCEL).
    DvcOut o = rig.ask(31, doc_properties(20, 2 | 4 | 8, four_copies, 4096));
    CHECK(o.messages.empty() && !o.closed);
    PrintPrompts::Prompt p;
    CHECK(rig.prompts.take_shown(&p));
    rig.prompts.answer(p.id, false, p.settings);
    const size_t before = rig.host.sent.size();
    CHECK(rig.xps->poll(*rig.dvc, rig.host.now));
    o = dvc_out(rig.host, before, 31);
    CHECK(o.messages.size() == 1 && field32(o.messages[0], 4) == 20 && field32(o.messages[0], 8) == 2 && field32(o.messages[0], 16) == 228);
  }
  {   // MXDC_GETPDEV_ADJUSTMENT_REQ: every property checked, no adjustment asked for.
    Bytes m = exps_header(0, 21, exps::kGetPdevAdjustment);
    add(m, blob(four_copies));
    add(m, blob({1, 2, 3}));
    le32(m, 2);
    const Bytes name = utf16("Resolution");
    le32(m, exps::kPropertyInt32), le32(m, uint32_t(name.size())), add(m, name), le32(m, 4), le32(m, 600);
    le32(m, exps::kPropertyBuffer), le32(m, uint32_t(name.size())), add(m, name), le32(m, 3), add(m, {7, 8, 9});
    Bytes want;
    le32(want, 0), le32(want, 21), le32(want, 0), le32(want, 0);
    CHECK(rig.one(31, m) == want);
    Bytes bad = exps_header(0, 22, exps::kGetPdevAdjustment);
    add(bad, blob({}));
    add(bad, blob({}));
    le32(bad, 1), le32(bad, exps::kPropertyInt64), le32(bad, 0), le32(bad, 4), le32(bad, 1);   // a 64-bit integer of 4 bytes
    DvcOut o = rig.ask(31, bad);
    CHECK(o.messages.empty() && o.closed);
  }
  CHECK(rig.open(32, XpsPrinting::kDriverName));
  {   // 3.1.2: a callback unanswered for 60 seconds fails and the channel is disconnected.
    Bytes init = exps_header(0, 1, exps::kInitPrinter);
    le32(init, 2);
    (void)rig.one(32, init);
    DvcOut o = rig.ask(32, doc_properties(2, 2 | 8, {}, 4096, exps::kAsyncDocProperties, 1));
    CHECK(o.messages.size() == 2);
    CHECK(rig.xps->busy());
    size_t before = rig.host.sent.size();
    CHECK(rig.xps->poll(*rig.dvc, rig.host.now + 59999));
    CHECK(!dvc_out(rig.host, before, 32).closed);
    CHECK(rig.xps->poll(*rig.dvc, rig.host.now + 60000));
    CHECK(dvc_out(rig.host, before, 32).closed && !rig.xps->busy());
  }
  CHECK(rig.host.error == SessionError::None);
}

void test_easy_print_no_interface(TestAllocator& a) {
  EasyRig rig(a, false);   // no PrintPrompts: the dialogs cannot be shown
  rig.start();
  CHECK(rig.open(40, XpsPrinting::kDriverName));
  Bytes init = exps_header(0, 1, exps::kInitPrinter);
  le32(init, 2);
  (void)rig.one(40, init);
  DvcOut o = rig.ask(40, doc_properties(2, 0x4E, {}, 0x100000, exps::kAsyncDocProperties, 1));
  CHECK(o.messages.size() == 2 && field32(o.messages[0], 8) == 0x80070032 && o.messages[1] == exps_header(1, 0, exps::kRelease));
  o = rig.ask(40, printer_properties(3, 0, 2));
  CHECK(o.messages.size() == 2 && field32(o.messages[0], 8) == 0x80070032);
  Bytes want;
  le32(want, 0), le32(want, 4), le32(want, 0xFFFFFFFF), le32(want, 50), le32(want, 0), le32(want, 0);
  CHECK(rig.one(40, doc_properties(4, 2 | 4 | 8, {}, 4096)) == want);
  CHECK(rig.xps->ui_count() == 0);
}

void test_easy_print_jobs(TestAllocator& a) {
  const std::string ticket = ps_ticket(
      "<psf:Feature name=\"psk:PageMediaSize\"><psf:Option name=\"psk:NorthAmericaLetter\"/></psf:Feature>"
      "<psf:Feature name=\"psk:JobDuplexAllDocumentsContiguously\"><psf:Option name=\"psk:TwoSidedLongEdge\"/></psf:Feature>"
      "<psf:ParameterInit name=\"psk:JobCopiesAllDocuments\"><psf:Value xsi:type=\"xsd:integer\">3</psf:Value></psf:ParameterInit>");
  const std::string package = xps_package(a, ticket);
  {   // PostScript: DR_PRN_USING_XPS, then the XPS document rendered with the ticket's copies, two sides and paper.
    EasyRig rig(a);
    rig.start();
    CHECK(rig.rdpdr(0x5052, 0x5543, rig.using_xps(2)) && rig.devices->xps_mode(2));
    CHECK(rig.job(package) == 0);
    CHECK(rig.printer->jobs.size() == 1 && rig.devices->jobs_submitted() == 1);
    if (rig.printer->jobs.size() == 1) {
      const std::string job = as_text(rig.printer->jobs[0]);
      CHECK(job.find("@PJL ENTER LANGUAGE=POSTSCRIPT") != std::string::npos);
      CHECK(job.find("/PageSize [612 792] /NumCopies 3 /Duplex true /Tumble false") != std::string::npos);
    }
    // What is not an XPS document fails the close: STATUS_FILE_CORRUPT_ERROR; a printer that takes no job: STATUS_PRINT_QUEUE_FULL.
    CHECK(rig.job("%!PS-Adobe-3.0\nshowpage\n") == 0xC0000102 && rig.printer->jobs.size() == 1);
    rig.printer->full = true;
    CHECK(rig.job(package) == 0xC00000C6);
    rig.printer->full = false;
    // An empty job prints nothing.
    const Completion c = rig.irp(0, 0, Bytes(32, 0));
    CHECK(rig.irp(DeviceRig::file_of(c), 2, Bytes(32, 0)).status == 0 && rig.printer->jobs.size() == 1);
    // A printer id that is not there, and a PDU too short.
    CHECK(rig.rdpdr(0x5052, 0x5543, rig.using_xps(9)));
    CHECK(!rig.rdpdr(0x5052, 0x5543, {1, 2, 3}) && rig.host.error == SessionError::Protocol);
  }
  {   // PCL.
    EasyRig rig(a, true, true);
    rig.start();
    CHECK(rig.rdpdr(0x5052, 0x5543, rig.using_xps(2)));
    CHECK(rig.job(package) == 0 && rig.printer->jobs.size() == 1);
    if (rig.printer->jobs.size() == 1) {
      const std::string job = as_text(rig.printer->jobs[0]);
      CHECK(job.find("@PJL SET DUPLEX=ON") != std::string::npos && job.find("@PJL SET BINDING=LONGEDGE") != std::string::npos);
      CHECK(job.find("\x1b&l3X") != std::string::npos && job.find("\x1b&l2A") != std::string::npos);   // three copies, Letter
    }
  }
  {   // Not in XPS mode (the server chose the class driver): the job is the printer's already.
    EasyRig rig(a);
    rig.start();
    CHECK(rig.job("%!PS-Adobe-3.0\nshowpage\n") == 0 && rig.printer->jobs.size() == 1 && as_text(rig.printer->jobs[0]) == "%!PS-Adobe-3.0\nshowpage\n");
  }
}

void test_easy_print_damage(TestAllocator& a) {
  Bytes devmode;
  {
    EasyRig rig(a);
    rig.start();
    CHECK(rig.open(20, XpsPrinting::kTicketName));
    Bytes bind = exps_header(0, 1, exps::kBindPrinter);
    le32(bind, 2), le32(bind, 1);
    (void)rig.one(20, bind);
    devmode = devmode_of_ticket(rig, 20, kLetterLandscapeThree);
  }
  Bytes bind = exps_header(0, 1, exps::kBindPrinter);
  le32(bind, 2), le32(bind, 1);
  Bytes init = exps_header(0, 1, exps::kInitPrinter);
  le32(init, 2);
  Bytes versions = exps_header(0, 2, exps::kGetSupportedVersions);
  le32(versions, 2);
  Bytes t2d = exps_header(0, 3, exps::kTicketToDevmode);
  add(t2d, xml_doc(kLetterLandscapeThree)), add(t2d, blob(devmode));
  Bytes d2t = exps_header(0, 4, exps::kDevmodeToTicket);
  add(d2t, blob(devmode)), add(d2t, xml_doc(kLetterLandscapeThree));
  Bytes caps_from = exps_header(0, 5, exps::kPrintCapsFromTicket);
  add(caps_from, xml_doc(kLetterLandscapeThree));
  Bytes validate = exps_header(0, 6, exps::kValidateTicket);
  add(validate, xml_doc(kLetterLandscapeThree));
  Bytes qi = exps_header(0, 7, exps::kQueryInterface);
  add(qi, Bytes(16, 1));
  const std::vector<Bytes> ticket_messages = {bind, versions, exps_header(0, 8, exps::kQueryDeviceNamespace), t2d, d2t, exps_header(0, 9, exps::kPrintCaps),
                                              caps_from, validate, qi, exps_header(0, 10, exps::kRelease)};
  Bytes convert = exps_header(0, 2, exps::kConvertDevmode);
  le32(convert, 1), add(convert, blob(devmode)), add(convert, blob(devmode)), le32(convert, 4096);
  Bytes cap = exps_header(0, 3, exps::kGetDeviceCap);
  add(cap, blob(devmode)), le16(cap, 16), le32(cap, 4096);
  Bytes move = exps_header(0, 4, exps::kMoveDocProperties);
  le32(move, 1), le32(move, 2);
  Bytes adjust = exps_header(0, 5, exps::kGetPdevAdjustment);
  add(adjust, blob(devmode)), add(adjust, blob({1, 2})), le32(adjust, 1), le32(adjust, exps::kPropertyByte), le32(adjust, 2), add(adjust, {65, 0}), le32(adjust, 1),
      adjust.push_back(5);
  const std::vector<Bytes> driver_messages = {init,
                                              exps_header(0, 6, exps::kGetAllDevCaps),
                                              convert,
                                              cap,
                                              doc_properties(7, 2 | 8, devmode, 4096),
                                              doc_properties(8, 2 | 4 | 8, devmode, 4096),
                                              doc_properties(9, 0x4E, devmode, 4096, exps::kAsyncDocProperties, 1),
                                              printer_properties(10, 1, 1),
                                              exps_header(0, 11, exps::kCancelAsyncDocProperties),
                                              exps_header(0, 12, exps::kCancelAsyncPrinterProperties),
                                              move,
                                              adjust};
  uint64_t seed = 900;
  for (int driver = 0; driver < 2; ++driver) {
    const std::vector<Bytes>& messages = driver ? driver_messages : ticket_messages;
    for (const Bytes& m : messages)
      damage(m, 120, seed++, [&](const Bytes& d) {
        EasyRig rig(a);
        rig.start();
        const uint32_t id = driver ? 31 : 20;
        if (!rig.open(id, driver ? XpsPrinting::kDriverName : XpsPrinting::kTicketName)) return;
        (void)rig.dvc->channel_message(view(data_pdu(3, id, driver ? init : bind)));
        // With a dialog open, so that cancels, moves and callbacks find one.
        (void)rig.dvc->channel_message(view(data_pdu(3, id, doc_properties(30, 0x4E, devmode, 4096, exps::kAsyncDocProperties, 1))));
        (void)rig.dvc->channel_message(view(data_pdu(3, id, d)));
        PrintPrompts::Prompt p;
        while (rig.prompts.take_shown(&p)) rig.prompts.answer(p.id, true, p.settings);
        (void)rig.xps->poll(*rig.dvc, rig.host.now);
        (void)rig.dvc->channel_message(view(data_pdu(3, id, d)));   // (and again, on whatever state that left)
        (void)rig.xps->poll(*rig.dvc, rig.host.now + 70000);
        CHECK(rig.host.error == SessionError::None);
      });
  }
  // The callback's reply, damaged.
  damage(exps_header(1, 0, 0), 60, seed++, [&](const Bytes& d) {
    EasyRig rig(a);
    rig.start();
    if (!rig.open(31, XpsPrinting::kDriverName)) return;
    (void)rig.dvc->channel_message(view(data_pdu(3, 31, init)));
    (void)rig.dvc->channel_message(view(data_pdu(3, 31, doc_properties(2, 2 | 8, devmode, 4096, exps::kAsyncDocProperties, 1))));
    (void)rig.dvc->channel_message(view(data_pdu(3, 31, d)));
    CHECK(rig.host.error == SessionError::None);
  });
  // DR_PRN_USING_XPS, damaged.
  Bytes using_xps;
  le16(using_xps, 0x5052), le16(using_xps, 0x5543), le32(using_xps, 2), le32(using_xps, 0);
  damage(using_xps, 60, seed++, [&](const Bytes& d) {
    EasyRig rig(a);
    rig.start();
    (void)rig.devices->channel_message(view(d));
  });
  // An XPS job, damaged: every close answers, nothing crashes.
  const std::string package = xps_package(a, kLetterLandscapeThree);
  Xorshift r(seed++);
  EasyRig rig(a);
  rig.start();
  CHECK(rig.rdpdr(0x5052, 0x5543, rig.using_xps(2)));
  for (int i = 0; i < 40; ++i) {
    std::string bad = package;
    if (i < 20) bad.resize(r.next() % package.size());
    else for (int k = 0; k < 4; ++k) bad[r.next() % bad.size()] ^= char(1u << (r.next() % 8));
    const uint32_t status = rig.job(bad);
    CHECK(status == 0 || status == 0xC0000102 || status == 0xC000009A || status == 0xC00000BB);
  }
}

// PrintPrompts between a session thread and an interface thread.
void test_print_prompts_threads() {
  PrintPrompts prompts;
  std::atomic<int> notified{0};
  prompts.set_notify([](void* c) { ++*static_cast<std::atomic<int>*>(c); }, &notified);
  constexpr int kQuestions = 400;
  std::atomic<bool> done{false};
  std::thread ui([&] {
    std::vector<uint32_t> open;
    while (!done.load()) {
      PrintPrompts::Prompt p;
      while (prompts.take_shown(&p)) open.push_back(p.id), (void)p;
      for (size_t i = 0; i < open.size();) {
        bool withdrawn = false, moved = false;
        int32_t x = 0, y = 0;
        (void)prompts.take_change(open[i], &withdrawn, &moved, &x, &y);
        document::xps::DriverSettings s;
        s.copies = uint16_t(open[i] % 999 + 1);
        prompts.answer(open[i], !withdrawn, s);
        open.erase(open.begin() + long(i));
      }
      std::this_thread::yield();
    }
  });
  int asked = 0, answered = 0, accepted = 0;
  std::vector<uint32_t> waiting;
  while (answered < kQuestions) {
    while (asked < kQuestions && waiting.size() < PrintPrompts::kMaxPrompts) {
      PrintPrompts::Prompt p;
      const uint32_t id = prompts.ask(p);
      if (!id) break;
      if (asked % 7 == 3) prompts.withdraw(id);
      if (asked % 5 == 1) prompts.move(id, asked, -asked);
      waiting.push_back(id);
      ++asked;
    }
    for (size_t i = 0; i < waiting.size();) {
      bool ok = false;
      document::xps::DriverSettings s;
      if (prompts.take_answer(waiting[i], &ok, &s)) {
        ++answered;
        accepted += ok;
        CHECK(!ok || s.copies == waiting[i] % 999 + 1);
        waiting.erase(waiting.begin() + long(i));
      } else {
        ++i;
      }
    }
    std::this_thread::yield();
  }
  done = true;
  ui.join();
  CHECK(answered == kQuestions && accepted > 0 && accepted < kQuestions && prompts.open_count() == 0 && notified.load() > 0);
  // The session ends with questions shown: they are withdrawn, and the interface's answers free them.
  PrintPrompts::Prompt p;
  const uint32_t id = prompts.ask(p);
  CHECK(id && prompts.take_shown(&p) && p.id == id);
  prompts.clear();
  bool withdrawn = false, moved = false;
  int32_t x = 0, y = 0;
  CHECK(prompts.take_change(id, &withdrawn, &moved, &x, &y) && withdrawn && prompts.open_count() == 1);
  prompts.answer(id, true, p.settings);
  CHECK(prompts.open_count() == 0);
}

void test_easy_print() {
  TestAllocator a;
  test_easy_print_announce(a);
  test_easy_print_ticket(a);
  test_easy_print_driver(a);
  test_easy_print_no_interface(a);
  test_easy_print_jobs(a);
  test_easy_print_damage(a);
  test_print_prompts_threads();
  CHECK(a.live == 0);
}

}  // namespace

int main() {
  const char* t = getenv("TMPDIR");
  std::string tmp = std::string(t && *t ? t : "/tmp") + "/rdpchannels-XXXXXX";
  std::vector<char> path(tmp.begin(), tmp.end());
  path.push_back(0);
  if (!mkdtemp(path.data())) {
    printf("RdpChannelsTest: no temporary folder\n");
    return 1;
  }
  tmp = path.data();

  printf("rdp8 bulk\n");
  test_rdp8();
  printf("dynamic channels\n");
  test_dynamic_channels();
  printf("channel set\n");
  test_channel_set();
  printf("display control\n");
  test_display_control();
  printf("sound\n");
  test_sound();
  printf("audio input\n");
  test_audio_input();
  printf("device redirection\n");
  test_devices(tmp);
  printf("smart-card redirection\n");
  test_smart_cards();
  printf("serial ports\n");
  test_serial_settings();
  test_serial_reads_writes();
  test_serial_events();
  printf("parallel ports\n");
  test_parallel();
  test_ports_damage();
  test_ports_channel(tmp);
  printf("short names\n");
  test_short_names();
  printf("drive on a file system with attributes and watches\n");
  test_drive_ram();
  printf("easy print\n");
  test_easy_print();
  const std::string cleanup = "rm -rf '" + tmp + "'";
  if (system(cleanup.c_str()) != 0) printf("  (the temporary folder was not removed)\n");
  if (g_failed) {
    printf("RdpChannelsTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("RdpChannelsTest: all passed\n");
  return 0;
}
