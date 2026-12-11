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

// Reference compressors for the RDP bulk compression formats, written for the tests from the specifications (MS-RDPBCGR 3.1.8.4 for RDP 4.0
// and 5.0, MS-RDPEGDI 3.1.8.1 for RDP 6.0, 3.1.8.2 and 2.2.2.4.1 for RDP 6.1), the way a server compresses: each keeps the history the
// decompressor keeps and makes the flags a server sends (PACKET_AT_FRONT when a packet does not fit after the history's offset, the data sent
// as it is with PACKET_FLUSHED when it would grow). Used by RdpBulkTest and by the fake server of RdpTest.
#pragma once
#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include "Network/RemoteDesktop/Rdp/RdpBulk.hpp"

namespace bulkref {

using Bytes = std::vector<uint8_t>;
namespace b = network::remote::rdp::bulk;

struct MsbWriter {
  Bytes out;
  uint32_t acc = 0, n = 0;   // n bits in acc (low bits)
  void put(uint32_t value, uint32_t bits) {
    for (uint32_t i = bits; i-- > 0;) {
      acc = (acc << 1) | ((value >> i) & 1);
      if (++n == 8) out.push_back(uint8_t(acc)), acc = 0, n = 0;
    }
  }
  Bytes finish() {
    if (n) out.push_back(uint8_t(acc << (8 - n))), acc = 0, n = 0;
    return out;
  }
};

struct LsbWriter {
  Bytes out;
  uint64_t acc = 0;
  uint32_t n = 0;
  void put(uint32_t value, uint32_t bits) {
    acc |= uint64_t(value & (bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1))) << n;
    n += bits;
    while (n >= 8) out.push_back(uint8_t(acc)), acc >>= 8, n -= 8;
  }
  Bytes finish() {
    if (n) out.push_back(uint8_t(acc)), acc = 0, n = 0;
    return out;
  }
};

struct Packet {
  uint8_t flags = 0;   // type | PACKET_* flags
  Bytes data;
};

// --- RDP 4.0 / 5.0 -------------------------------------------------------------------------------------------------------------------------
struct Mppc {
  explicit Mppc(bool big) : big(big), size(big ? 65536 : 8192), history(size, 0), heads(1 << 14, -1) {}
  bool big;
  uint32_t size;
  Bytes history;
  uint32_t offset = 0;
  std::vector<int32_t> heads;   // last history position of each hash of 3 bytes
  bool flush_next = false;
  bool allow_wrap = true;       // use matches in the old bytes at the end of the history

  static uint32_t hash(const uint8_t* p) { return (uint32_t(p[0]) * 2654435761u ^ uint32_t(p[1]) * 40503u ^ p[2]) & 0x3FFF; }

  void literal(MsbWriter& w, uint8_t c) {
    if (c < 0x80) w.put(c, 8);
    else w.put(0x100 | (c & 0x7F), 9);   // 10 + 7 bits
  }
  void copy(MsbWriter& w, uint32_t offset, uint32_t length) {
    if (big) {
      if (offset < 64) w.put(0x1F, 5), w.put(offset, 6);
      else if (offset < 320) w.put(0x1E, 5), w.put(offset - 64, 8);
      else if (offset < 2368) w.put(0xE, 4), w.put(offset - 320, 11);
      else w.put(0x6, 3), w.put(offset - 2368, 16);
    } else {
      if (offset < 64) w.put(0xF, 4), w.put(offset, 6);
      else if (offset < 320) w.put(0xE, 4), w.put(offset - 64, 8);
      else w.put(0x6, 3), w.put(offset - 320, 13);
    }
    if (length == 3) return w.put(0, 1);
    uint32_t extra = 31 - uint32_t(__builtin_clz(length));   // length in [2^extra, 2^(extra+1))
    w.put(((1u << (extra - 1)) - 1) << 1, extra);            // extra - 1 ones and a zero
    w.put(length & ((1u << extra) - 1), extra);
  }

  Packet compress(const Bytes& in) {
    Packet p;
    p.flags = big ? b::kType64K : b::kType8K;
    if (flush_next) {
      std::fill(history.begin(), history.end(), 0);
      std::fill(heads.begin(), heads.end(), -1);
      offset = 0;
      p.flags |= b::kFlushed;
      flush_next = false;
    }
    if (in.size() > size - offset) {
      offset = 0;
      p.flags |= b::kAtFront;
    }
    if (in.size() > size) {   // (cannot be sent compressed at all)
      p.flags = uint8_t((p.flags & b::kTypeMask) | b::kFlushed);
      p.data = in;
      flush_next = true;
      return p;
    }
    const uint32_t start = offset, end = offset + uint32_t(in.size());
    if (!in.empty()) memcpy(&history[start], in.data(), in.size());
    MsbWriter w;
    const uint32_t mask = size - 1, max_length = big ? 65535 : 8191;
    for (uint32_t at = start; at < end;) {
      uint32_t best = 0, best_offset = 0;
      if (end - at >= 3) {
        const uint32_t h = hash(&history[at]);
        const int32_t candidate = heads[h];
        if (candidate >= 0 && uint32_t(candidate) != at && (uint32_t(candidate) < at || (allow_wrap && uint32_t(candidate) >= end))) {
          const uint32_t s = uint32_t(candidate);
          const uint32_t distance = (at - s) & mask;
          uint32_t n = 0;
          while (at + n < end && n < max_length && history[(s + n) & mask] == history[at + n]) ++n;
          if (n >= 3 && distance > 0) best = n, best_offset = distance;
        }
      }
      if (best) {
        copy(w, best_offset, best);
        for (uint32_t i = 0; i < best && at + i + 3 <= end; ++i) heads[hash(&history[at + i])] = int32_t(at + i);
        at += best;
      } else {
        literal(w, history[at]);
        if (end - at >= 3) heads[hash(&history[at])] = int32_t(at);
        ++at;
      }
    }
    Bytes data = w.finish();
    if (data.size() >= in.size() && !in.empty()) {   // (grows: sent as it is, and both ends start again)
      p.flags = uint8_t((p.flags & (b::kTypeMask | b::kFlushed)));
      p.data = in;
      flush_next = true;
      return p;
    }
    offset = end;
    p.flags |= b::kCompressed;
    p.data = std::move(data);
    return p;
  }
};

// --- RDP 6.0 -----------------------------------------------------------------------------------------------------------------------------
struct Ncrush {
  Bytes history = Bytes(65536, 0);
  uint32_t offset = 0;
  uint32_t cache[4] = {};
  std::vector<int32_t> heads = std::vector<int32_t>(1 << 15, -1);
  bool flush_next = false;
  bool use_cache = true;

  static uint32_t hash(const uint8_t* p) { return (uint32_t(p[0]) * 2654435761u ^ uint32_t(p[1]) * 97u) & 0x7FFF; }
  void lec(LsbWriter& w, uint32_t symbol) { w.put(b::kLecCodes[symbol], b::kLecLengths[symbol]); }

  void copy(LsbWriter& w, uint32_t distance, uint32_t length) {
    int hit = -1;
    for (int i = 0; use_cache && i < 4; ++i)
      if (cache[i] == distance) hit = i;
    if (hit >= 0) {
      lec(w, 289 + uint32_t(hit));
      std::swap(cache[0], cache[hit]);
    } else {
      uint32_t index = 0;
      while (index + 1 < 32 && b::kCopyOffsetBase[index + 1] <= distance + 1) ++index;
      lec(w, 257 + index);
      w.put(distance - (b::kCopyOffsetBase[index] - 1), b::kCopyOffsetBits[index]);
      cache[3] = cache[2], cache[2] = cache[1], cache[1] = cache[0], cache[0] = distance;
    }
    uint32_t index = 28;
    if (length <= 514 + 255) {
      index = 0;
      while (index + 1 < 28 && b::kLomBase[index + 1] <= length) ++index;
    }
    w.put(b::kLomCodes[index], b::kLomLengths[index]);
    w.put(length - b::kLomBase[index], b::kLomBits[index]);
  }

  Packet compress(const Bytes& in) {
    Packet p;
    p.flags = b::kTypeRdp6;
    if (flush_next) {
      std::fill(history.begin(), history.end(), 0);
      std::fill(heads.begin(), heads.end(), -1);
      offset = 0;
      for (uint32_t& c : cache) c = 0;
      p.flags |= b::kFlushed;
      flush_next = false;
    }
    if (in.size() > 65536 - offset) {
      // The last 32 KB move to the front (as the decompressor does).
      const uint32_t keep = offset < 32768 ? offset : 32768;
      Bytes moved(65536, 0);
      memcpy(&moved[32768 - keep], &history[offset - keep], keep);
      history = moved;
      std::fill(heads.begin(), heads.end(), -1);
      offset = 32768;
      p.flags |= b::kAtFront;
    }
    if (in.size() > 65536 - offset) {
      p.flags = uint8_t(b::kTypeRdp6 | b::kFlushed);
      p.data = in;
      flush_next = true;
      return p;
    }
    const uint32_t start = offset, end = offset + uint32_t(in.size());
    if (!in.empty()) memcpy(&history[start], in.data(), in.size());
    LsbWriter w;
    for (uint32_t at = start; at < end;) {
      uint32_t best = 0, best_distance = 0;
      // The cached offsets first (they are cheap), then the hash.
      for (uint32_t i = 0; use_cache && i < 4; ++i) {
        const uint32_t d = cache[i];
        if (d == 0 || d > at) continue;
        uint32_t n = 0;
        while (at + n < end && n < 16385 && history[at - d + n] == history[at + n]) ++n;
        if (n >= 2 && n > best) best = n, best_distance = d;
      }
      if (end - at >= 2) {
        const int32_t candidate = heads[hash(&history[at])];
        if (candidate >= 0 && uint32_t(candidate) < at) {
          const uint32_t d = at - uint32_t(candidate);
          uint32_t n = 0;
          while (at + n < end && n < 16385 && history[at - d + n] == history[at + n]) ++n;
          if (n >= 2 && n > best + 1) best = n, best_distance = d;
        }
      }
      if (best) {
        copy(w, best_distance, best);
        for (uint32_t i = 0; i < best && at + i + 2 <= end; ++i) heads[hash(&history[at + i])] = int32_t(at + i);
        at += best;
      } else {
        lec(w, history[at]);
        if (end - at >= 2) heads[hash(&history[at])] = int32_t(at);
        ++at;
      }
    }
    lec(w, 256);
    Bytes data = w.finish();
    if (data.size() >= in.size() && !in.empty()) {
      p.flags = uint8_t(b::kTypeRdp6 | (p.flags & b::kFlushed));
      p.data = in;
      flush_next = true;
      return p;
    }
    offset = end;
    p.flags |= b::kCompressed;
    p.data = std::move(data);
    return p;
  }
};

// --- RDP 6.1 -----------------------------------------------------------------------------------------------------------------------------
struct Xcrush {
  static constexpr uint32_t kSize = 2000000;
  Bytes history = Bytes(kSize, 0);
  uint32_t offset = 0;
  std::vector<int32_t> heads = std::vector<int32_t>(1 << 16, -1);
  Mppc inner{true};
  bool first = true;
  uint32_t choice = 0;   // which packets use the level-2 compressor (bit i: packet i % 32)
  uint32_t count = 0;

  static uint32_t hash(const uint8_t* p) {
    uint32_t h = 0;
    for (int i = 0; i < 8; ++i) h = h * 31 + p[i];
    return h & 0xFFFF;
  }

  Packet compress(const Bytes& in) {
    Packet p;
    p.flags = b::kTypeRdp61 | b::kCompressed;
    if (first) p.flags |= b::kFlushed, first = false;
    uint8_t level1 = 0;
    if (in.size() > kSize - offset) {
      std::fill(history.begin(), history.end(), 0);
      std::fill(heads.begin(), heads.end(), -1);
      offset = 0;
      level1 |= b::kL1AtFront;
    }
    const uint32_t start = offset, end = offset + uint32_t(in.size());
    if (!in.empty()) memcpy(&history[start], in.data(), in.size());
    struct Match {
      uint16_t length, output;
      uint32_t from;
    };
    std::vector<Match> matches;
    Bytes literals;
    for (uint32_t at = start; at < end;) {
      if (end - at >= 8) {
        const uint32_t h = hash(&history[at]);
        const int32_t candidate = heads[h];
        heads[h] = int32_t(at);
        if (candidate >= 0 && uint32_t(candidate) < at) {
          uint32_t n = 0;
          while (at + n < end && n < 65535 && history[uint32_t(candidate) + n] == history[at + n]) ++n;
          if (n >= 8) {
            matches.push_back({uint16_t(n), uint16_t(at - start), uint32_t(candidate)});
            for (uint32_t i = 1; i < n && at + i + 8 <= end; i += 3) heads[hash(&history[at + i])] = int32_t(at + i);
            at += n;
            continue;
          }
        }
      }
      literals.push_back(history[at++]);
    }
    offset = end;
    Bytes level1_data;
    if (matches.empty()) {
      level1 |= b::kL1NoCompression;
      level1_data = in;
    } else {
      level1 |= b::kL1Compressed;
      level1_data.push_back(uint8_t(matches.size())), level1_data.push_back(uint8_t(matches.size() >> 8));
      for (const Match& m : matches) {
        const uint8_t d[8] = {uint8_t(m.length), uint8_t(m.length >> 8), uint8_t(m.output), uint8_t(m.output >> 8),
                              uint8_t(m.from), uint8_t(m.from >> 8), uint8_t(m.from >> 16), uint8_t(m.from >> 24)};
        level1_data.insert(level1_data.end(), d, d + 8);
      }
      level1_data.insert(level1_data.end(), literals.begin(), literals.end());
    }
    uint8_t level2 = 0;
    if ((choice >> (count++ % 32)) & 1) {
      const Packet inner_packet = inner.compress(level1_data);
      level1 |= b::kL1InnerCompression;
      level2 = uint8_t(inner_packet.flags | b::kType64K);
      level1_data = inner_packet.data;
    }
    p.data.push_back(level1);
    p.data.push_back(level2);
    p.data.insert(p.data.end(), level1_data.begin(), level1_data.end());
    return p;
  }
};

}  // namespace bulkref
