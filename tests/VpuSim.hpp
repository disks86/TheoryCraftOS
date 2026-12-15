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

#pragma once
// A pretend Intel NPU for the compiler's tests: it takes a command buffer out of memory as the firmware does and carries out what it finds there, for Meteor Lake
// (V37xx) or Lunar Lake (V40xx). It shares no code with the compiler: the structures are read by position, from Intel's published headers. It is strict: a bit it does
// not know, a task that is not where a link says, a barrier counted wrongly or a copy outside a tile's working memory ends the run with a reason.
//
// The copy engines and the DPUs run in no fixed order: a random number decides who goes on next and whether a task moves its bytes when it starts or when it ends,
// so that a missing barrier shows as a wrong sum sooner or later.
#include <stdint.h>
#include <stdio.h>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

struct VpuSim {
  // Copies between the caller's buffer and the NPU's view of memory. False if the NPU may not.
  using Read = std::function<bool(uint64_t address, uint8_t* to, uint64_t bytes)>;
  using Write = std::function<bool(uint64_t address, const uint8_t* from, uint64_t bytes)>;

  bool later;  // V40xx
  Read read_memory;
  Write write_memory;
  uint64_t random = 0x9E3779B97F4A7C15ull;
  std::string error;
  uint64_t inferences = 0, copies = 0, convolutions = 0, bytes_in = 0, bytes_out = 0;
  std::vector<std::vector<uint8_t>> tiles;  // each tile's 2 MB

  VpuSim(bool v40xx, Read read, Write write) : later(v40xx), read_memory(std::move(read)), write_memory(std::move(write)), tiles(v40xx ? 6 : 2, std::vector<uint8_t>(kTile, 0xA5)) {}

  bool run(uint64_t command_buffer) {
    error.clear();
    uint8_t h[48];
    if (command_buffer % 64 || !read_memory(command_buffer, h, sizeof h)) return fail("command buffer");
    const uint32_t size = u32(h), offset = u32(h + 4);
    if (u32(h + 8) != (4u << 16 | 17) || u32(h + 12) || u64(h + 16) || u64(h + 24) || u64(h + 32) || offset < 48 || offset > size || size > 1u << 20) return fail("command buffer header");
    const uint64_t save = u64(h + 40);
    uint8_t byte;
    if (save % 64 || save < command_buffer + 48 || save + 64 > command_buffer + offset || !read_memory(save, &byte, 1)) return fail("context save area");
    for (uint32_t at = offset; at < size;) {
      uint8_t c[32] = {};
      if (size - at < 4 || !read_memory(command_buffer + at, c, 4)) return fail("command");
      const uint32_t type = u16(c), bytes = u16(c + 2);
      if (bytes < 8 || bytes % 8 || bytes > size - at) return fail("command size");
      if (type == 0x0306) {
        if (bytes != 32 || !read_memory(command_buffer + at, c, 32) || u32(c + 24) != 384) return fail("inference command");
        if (!inference(u64(c + 16))) return false;
      } else if (type != 0x0001) return fail("unknown command");
      at += bytes;
    }
    return true;
  }

 private:
  static constexpr uint32_t kTile = 2u << 20, kNone = UINT32_MAX;
  static uint16_t u16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
  static uint32_t u32(const uint8_t* p) { return u16(p) | uint32_t{u16(p + 2)} << 16; }
  static uint64_t u64(const uint8_t* p) { return u32(p) | uint64_t{u32(p + 4)} << 32; }
  bool fail(const std::string& why) {
    if (error.empty()) error = why;
    return false;
  }
  uint32_t next(uint32_t below) {
    random ^= random << 13, random ^= random >> 7, random ^= random << 17;
    return static_cast<uint32_t>(random >> 20) % below;
  }

  struct Barrier { uint32_t following, producers, consumers, real; };
  struct Task {
    bool dpu = false;
    uint64_t wait = 0, update = 0;
    uint32_t start_after = 0, clean_after = 0;
    // a copy
    uint64_t from = 0, to = 0;
    uint32_t bytes = 0;
    // a convolution
    uint32_t tile = 0, input = 0, output = 0, table = 0, weights = 0, width = 0, height = 0, depth = 0, channels = 0;
  };
  struct Running { Task task; bool early; };
  struct Queue {
    std::vector<Task> tasks;
    size_t started = 0;
    uint32_t at_once = 1;
    std::vector<Running> running;
  };
  struct Reference { uint64_t address, count; };

  // Where a tile's address leads: the tile and the offset in it.
  bool local(uint64_t address, uint32_t bytes, uint32_t* tile, uint32_t* offset) {
    if (!later) {
      if (address < 0x2E000000 || address >= 0x2E000000 + 2ull * kTile) return false;
      *tile = static_cast<uint32_t>((address - 0x2E000000) / kTile), *offset = address % kTile;
    } else {
      const uint64_t mask = address >> 21 & 63;
      if ((address & ~((64ull << 21) - 1)) != 0x40000000 || mask == 0 || (mask & (mask - 1))) return false;
      *tile = static_cast<uint32_t>(__builtin_ctzll(mask)), *offset = address % kTile;
    }
    return bytes <= kTile - *offset;
  }
  // The same for the part programs may use.
  bool working(uint64_t address, uint32_t bytes, uint32_t* tile, uint32_t* offset) {
    const uint32_t first = later ? 96u << 10 : 80u << 10, size = later ? 1440u << 10 : 1968u << 10;
    return local(address, bytes, tile, offset) && *offset >= first && *offset + bytes <= first + size;
  }
  bool is_local(uint64_t address) const { return later ? address >> 27 == 0x40000000 >> 27 : address >> 22 == 0x2E000000 >> 22; }

  bool reference(const std::vector<uint8_t>& s, uint32_t at, Reference* r) {
    if (u64(&s[at]) || u64(&s[at + 8]) || u64(&s[at + 16])) return fail("reserved part of a list");
    *r = {u64(&s[at + 24]), u64(&s[at + 32])};
    if (r->count > 1u << 20 || (r->count && !r->address)) return fail("list");
    return true;
  }
  bool fetch(const Reference& r, uint32_t size, uint32_t alignment, std::vector<uint8_t>* out) {
    out->resize(r.count * size);
    return (r.address % alignment == 0 && (r.count == 0 || read_memory(r.address, out->data(), out->size()))) || fail("tasks not readable");
  }
  // Checks words against what they may be: every register not named must be zero.
  bool only(const uint8_t* p, uint32_t words, std::vector<std::pair<uint32_t, uint32_t>> expected, const char* what) {
    std::vector<uint32_t> want(words, 0);
    for (const auto& e : expected) want[e.first] = e.second;
    for (uint32_t i = 0; i < words; ++i)
      if (u32(p + i * 4) != want[i]) {
        char text[128];
        snprintf(text, sizeof text, "%s: word %u is 0x%x and not 0x%x", what, i, u32(p + i * 4), want[i]);
        return fail(text);
      }
    return true;
  }

  bool copies_37xx(const Reference& list, uint32_t port, Queue* q) {
    std::vector<uint8_t> t;
    if (!fetch(list, 128, 64, &t)) return false;
    for (uint64_t i = 0; i < list.count; ++i) {
      const uint8_t* p = &t[i * 128];
      const uint64_t slot = 0x2E000000 + (17u << 10) + uint64_t{port} * kTile + (i + 1) % 256 * 128;
      if (u64(p) != (i + 1 < list.count ? slot : 0)) return fail("link of a copy");
      const uint64_t cfg = u64(p + 8);
      if ((cfg & 3) != 1 || (cfg >> 29 & 1) != 1 || cfg >> 30 || (cfg >> 11 & 0xFF) != 0 || (cfg >> 26 & 7) != 0) return fail("configuration of a copy");
      Task k;
      k.from = u64(p + 16), k.to = u64(p + 24), k.bytes = u32(p + 32);
      if (u32(p + 36) || u32(p + 40) || u32(p + 44)) return fail("planes of a copy");
      for (int f = 48; f < 64; f += 4) if (u32(p + f) != k.bytes) return fail("lines of a copy");
      k.update = u64(p + 64), k.wait = u64(p + 72), k.start_after = u32(p + 80), k.clean_after = u32(p + 84);
      for (int f = 88; f < 128; ++f) if (p[f]) return fail("rest of a copy");
      q->tasks.push_back(k);
    }
    q->at_once = 3;
    return true;
  }

  bool copies_40xx(const Reference& list, uint32_t ring, uint32_t slots, bool from_memory, Queue* q) {
    std::vector<uint8_t> t;
    if (!fetch(list, 224, 32, &t)) return false;
    for (uint64_t i = 0; i < list.count; ++i) {
      const uint8_t* p = &t[i * 224];
      if (u64(p) != (i + 1 < list.count ? 0x40200000 + ring + (i + 1) % slots * 224 : 0)) return fail("link of a copy");
      if (u64(p + 8) || u64(p + 16) != 0x00010000BFFFF000ull) return fail("configuration of a copy");
      Task k;
      k.bytes = u32(p + 24), k.from = u64(p + 40), k.to = u64(p + 48);
      if (u32(p + 28) != k.bytes || u64(p + 32) || u64(p + 56) || u64(p + 80) || u64(p + 88)) return fail("rest of a copy");
      k.update = u64(p + 64), k.wait = u64(p + 72);
      for (int f = 96; f < 192; ++f) if (p[f]) return fail("dimensions of a copy");
      k.start_after = u32(p + 192), k.clean_after = u32(p + 196);
      for (int f = 200; f < 224; ++f) if (p[f]) return fail("end of a copy");
      if (is_local(k.from) == from_memory) return fail("copy in the wrong list");
      q->tasks.push_back(k);
    }
    q->at_once = 3;
    return true;
  }

  // The grid of the multipliers as both ends of the DPU name it.
  bool grid(uint32_t odu, uint32_t idu) { return (odu == 1 && idu == 1) || (odu == 2 && idu == 0) || (odu == 3 && idu == 3) || fail("grid"); }

  bool convolutions_37xx(const Reference& invariants, const Reference& variants, Queue* q) {
    std::vector<uint8_t> inv, var;
    if (!fetch(invariants, 304, 8, &inv) || !fetch(variants, 64, 4, &var) || (variants.count != invariants.count && fail("variants"))) return false;
    for (uint64_t i = 0; i < invariants.count; ++i) {
      const uint8_t *p = &inv[i * 304], *v = &var[i * 64];
      const auto r = [&](uint32_t w) { return u32(p + w * 4); };
      Task k;
      k.dpu = true;
      k.tile = p[298];
      if (k.tile > 1) return fail("tile of a convolution");
      const uint32_t base = 0x2E000000 + k.tile * kTile, odu_grid = r(30) >> 25 & 3;
      k.width = r(16) & 0x3FFF, k.height = r(16) >> 14, k.depth = r(17), k.channels = (r(34) >> 13) + 1;
      const uint32_t input = r(23), table = r(15), weights = r(29), output = r(40);
      std::vector<std::pair<uint32_t, uint32_t>> e = {
          {11, 1u << 31}, {12, 0x40218220}, {15, table}, {16, k.width | k.height << 14}, {17, k.depth}, {19, 0x822}, {23, input}, {24, input}, {27, 0x200}, {28, 0x602},
          {29, weights}, {30, 4u | 1u << 17 | odu_grid << 25}, {34, (k.height - 1) | (k.channels - 1) << 13}, {35, k.width - 1}, {38, 1}, {39, 0x403}, {40, output}, {41, output},
          {52, 1u << 16}, {54, 1u << 16}, {57, 0x7FFFFFFF}, {58, 0x80000000}, {60, 1u << 7}, {64, 1u << 3}, {2, 0x20000}, {4, 0x20000}, {6, 0x20000}};
      if (!only(p, 65, e, "invariant")) return false;
      if (u32(p + 260) != kNone || u16(p + 296) != 1 || p[299] || p[300]) return fail("end of an invariant");
      k.wait = u64(p + 264), k.update = u64(p + 272), k.start_after = u32(p + 288), k.clean_after = u32(p + 292);
      if (p[280] ? p[280] > 8 || k.wait != uint64_t{p[281]} << (8 * (p[280] - 1)) : p[281] != 0) return fail("barrier group");
      const uint32_t idu_grid = u32(v + 16) & 3;
      std::vector<std::pair<uint32_t, uint32_t>> ve = {{0, k.width | k.height << 14}, {1, k.depth}, {4, idu_grid | 0x40080010}, {5, (k.height - 1) | (k.channels - 1) << 13}, {6, k.width - 1},
          {9, k.depth}, {10, k.channels}, {11, static_cast<uint32_t>(0x2E000000 + (17u << 10) + 256 * 128 + i % 32 * 304)}, {12, static_cast<uint32_t>(i)}, {13, table}, {14, kNone}, {15, k.tile}};
      if (!only(v, 16, ve, "variant") || !grid(odu_grid, idu_grid)) return false;
      if (input < base || output < base || table < base || weights < base) return fail("a convolution's addresses are not on its tile");
      k.input = input - base, k.output = output - base, k.table = table - base, k.weights = weights - base;
      q->tasks.push_back(k);
    }
    return true;
  }

  bool convolutions_40xx(const Reference& invariants, const Reference& variants, uint32_t tile, Queue* q) {
    std::vector<uint8_t> inv, var;
    if (!fetch(invariants, 352, 32, &inv) || !fetch(variants, 224, 32, &var) || (variants.count != invariants.count && fail("variants"))) return false;
    for (uint64_t i = 0; i < invariants.count; ++i) {
      const uint8_t *p = &inv[i * 352], *v = &var[i * 224];
      const auto r = [&](uint32_t w) { return u32(p + w * 4); };
      const uint32_t own = (15u << 10) + static_cast<uint32_t>(i % 64) * 352, variant = (15u << 10) + 64 * 352 + static_cast<uint32_t>(i % 128) * 224;
      Task k;
      k.dpu = true, k.tile = tile;
      const uint32_t odu_grid = r(24) >> 25 & 3, input = r(17), tag = static_cast<uint32_t>(i % 65535 + 1);
      k.width = r(10) & 0x3FFF, k.height = r(10) >> 14, k.depth = r(11), k.channels = (r(28) >> 13) + 1;
      std::vector<std::pair<uint32_t, uint32_t>> e = {{0, 0x4000000}, {1, 0x4000000}, {2, 0x4000000}, {3, 0x4000000}, {4, 0x18000}, {8, 1u << 31}, {9, 0x40218220},
          {10, k.width | k.height << 14}, {11, k.depth}, {13, 0x822 | own / 32 << 16}, {17, input}, {18, input}, {19, input}, {20, input}, {21, 0x200}, {23, r(23)},
          {24, 5u | 1u << 17 | odu_grid << 25}, {28, (k.height - 1) | (k.channels - 1) << 13}, {29, k.width - 1}, {39, 1u << 16}, {40, 0x7FFFFFFF}, {41, 0x80000000}, {46, 1u << 3},
          {47, r(47)}, {55, tag}};
      if (!only(p, 72, e, "invariant")) return false;
      if (u64(p + 288) || u64(p + 304) || u64(p + 320) || u64(p + 336) || u16(p + 344) != 1 || p[346] != tile || p[347]) return fail("end of an invariant");
      k.wait = u64(p + 296), k.update = u64(p + 312), k.start_after = u32(p + 328), k.clean_after = u32(p + 332);
      const uint32_t idu_grid = u32(v + 20) & 3, table = u32(v + 188);
      std::vector<std::pair<uint32_t, uint32_t>> ve = {{0, own / 32 | tag << 16}, {1, k.width | k.height << 14}, {2, k.depth}, {5, idu_grid | 0x40000010}, {7, 0x4000},
          {8, static_cast<uint32_t>(k.wait)}, {9, static_cast<uint32_t>(k.wait >> 32)}, {12, static_cast<uint32_t>(k.update)}, {13, static_cast<uint32_t>(k.update >> 32)},
          {40, 0x143 | (variant / 32 & 1) << 14 | (variant / 32 & ~1u) << 16}, {43, (k.height - 1) | (k.channels - 1) << 13}, {44, k.width - 1}, {45, k.depth}, {46, k.channels}, {47, table},
          {48, 0x40000000 | 1u << (21 + tile) | own}, {50, static_cast<uint32_t>(i)}};
      if (!only(v, 56, ve, "variant") || !grid(odu_grid, idu_grid)) return false;
      k.input = input, k.output = r(47), k.table = table, k.weights = r(23);
      q->tasks.push_back(k);
    }
    return true;
  }

  bool inside(uint32_t offset, uint64_t bytes) {
    const uint32_t first = later ? 96u << 10 : 80u << 10, end = later ? 1536u << 10 : 2048u << 10;
    return (offset % 16 == 0 && offset >= first && offset < end && bytes <= end - offset) || fail("a convolution leaves the tile's working memory");
  }

  // What a task does, at once.
  bool carry_out(const Task& k) {
    uint32_t tile = 0, offset = 0;
    if (!k.dpu) {
      ++copies;
      if (k.bytes == 0) return fail("empty copy");
      if (is_local(k.from)) {
        if (!working(k.from, k.bytes, &tile, &offset) || is_local(k.to)) return fail("where a copy comes from");
        bytes_out += k.bytes;
        return write_memory(k.to, &tiles[tile][offset], k.bytes) || fail("copy to memory");
      }
      if (!is_local(k.to) || !working(k.to, k.bytes, &tile, &offset)) return fail("where a copy goes");
      bytes_in += k.bytes;
      return read_memory(k.from, &tiles[tile][offset], k.bytes) || fail("copy from memory");
    }
    ++convolutions;
    std::vector<uint8_t>& m = tiles[k.tile];
    if (k.width - 1 > 8191 || k.height - 1 > 8191 || k.depth - 1 > 8191 || k.channels - 1 > 8191 || k.channels % 16 || k.depth % 16) return fail("size of a convolution");
    const uint64_t positions = uint64_t{k.width} * k.height;
    if (!inside(k.input, positions * k.depth) || !inside(k.output, positions * k.channels * 4) || !inside(k.table, uint64_t{k.channels} * 16)) return false;
    for (uint32_t z = 0; z < k.channels; ++z) {
      const uint8_t* t = &m[k.table + z * 16];
      const uint64_t weights = uint64_t{k.weights} + (u32(t) & 0xFFFFFFF);
      const uint32_t scale = u32(t + 8);
      const int32_t bias = static_cast<int32_t>(u32(t + 12));
      if (u32(t + 4) != 0xFFFFFF || scale & 0xFF || weights >= kTile || !inside(static_cast<uint32_t>(weights), k.depth)) return fail("weight table");
      for (uint64_t at = 0; at < positions; ++at) {
        int64_t sum = bias;
        for (uint32_t c = 0; c < k.depth; ++c) sum += static_cast<int8_t>(m[k.input + at * k.depth + c]) * static_cast<int8_t>(m[weights + c]);
        sum = sum * static_cast<int16_t>(scale >> 16) >> (scale >> 8 & 63);
        const uint32_t v = static_cast<uint32_t>(static_cast<int32_t>(std::clamp<int64_t>(sum, INT32_MIN, INT32_MAX)));
        for (int b = 0; b < 4; ++b) m[k.output + (at * k.channels + z) * 4 + b] = static_cast<uint8_t>(v >> (8 * b));
      }
    }
    return true;
  }

  bool inference(uint64_t address) {
    ++inferences;
    uint8_t h[384];
    if (address % 64 || !read_memory(address, h, sizeof h)) return fail("inference");
    const uint32_t tile_count = h[18], barrier_count = h[19];
    Reference mapped{u64(h + 368), u64(h + 376)};
    if (u64(h) || h[20] || tile_count == 0 || tile_count > tiles.size() || barrier_count == 0 || barrier_count > (later ? std::min(64u, 16 * tile_count) : 32 * tile_count) || mapped.count != 1) return fail("inference header");
    std::vector<uint8_t> m(later ? 1728 : 448);
    if (mapped.address % 64 || !read_memory(mapped.address, m.data(), m.size())) return fail("mapped inference");
    std::vector<Queue> queues;
    Reference barriers{}, unused{};
    if (u32(&m[0]) != (later ? 11u << 16 | 15 : 7u << 16)) return fail("version");
    if (!later) {
      if (u32(&m[24]) != 256 || u32(&m[28]) != 32 || u32(&m[32]) != 256) return fail("rings");
      Reference dma[2], invariants, variants;
      if (!reference(m, 48, &dma[0]) || !reference(m, 88, &dma[1]) || !reference(m, 128, &invariants) || !reference(m, 168, &variants) || !reference(m, 208, &unused) || unused.count ||
          !reference(m, 248, &unused) || unused.count || !reference(m, 288, &barriers)) return fail("lists");
      queues.resize(3);
      if (!copies_37xx(dma[0], 0, &queues[0]) || !copies_37xx(dma[1], 1, &queues[1]) || !convolutions_37xx(invariants, variants, &queues[2])) return false;
      queues[2].at_once = tile_count;
      for (const Task& t : queues[2].tasks) if (t.tile >= tile_count) return fail("tile not asked for");
    } else {
      if (u32(&m[32]) != 64 || u32(&m[36]) != 16 || u32(&m[40]) != 64 || u32(&m[44]) != 128) return fail("rings");
      const uint32_t loads = (15u << 10) + 64 * 352 + 128 * 224 + 64 * 40 + 64 * 96, stores = loads + 64 * 224;
      queues.resize(2 + tile_count);
      for (uint32_t t = 0; t < 6; ++t) {
        Reference ddr, cmx, invariants, variants;
        if (!reference(m, 64 + t * 40, &ddr) || !reference(m, 304 + t * 40, &cmx) || !reference(m, 544 + t * 40, &invariants) || !reference(m, 784 + t * 40, &variants)) return false;
        if (t && (ddr.count || cmx.count)) return fail("a second copy engine");
        if (t == 0 && (!copies_40xx(ddr, loads, 64, true, &queues[0]) || !copies_40xx(cmx, stores, 16, false, &queues[1]))) return false;
        if (t >= tile_count ? invariants.count || variants.count : !convolutions_40xx(invariants, variants, t, &queues[2 + t])) return fail("tile not asked for");
      }
      for (uint32_t at = 1024; at < 1544; at += 40) if (!reference(m, at, &unused) || unused.count) return fail("lists");
      if (!reference(m, 1544, &barriers) || u64(&m[1680]) || !reference(m, 1688, &unused) || unused.count) return fail("lists");
    }
    std::vector<uint8_t> b;
    if (!fetch(barriers, 12, 4, &b)) return false;
    std::vector<Barrier> list;
    std::vector<uint32_t> last(64, kNone);
    for (uint32_t i = 0; i < barriers.count; ++i) {
      const uint8_t* p = &b[i * 12];
      list.push_back({u32(p), u16(p + 4), u16(p + 6), p[8]});
      if (p[8] >= barrier_count || p[9] || p[10] || p[11]) return fail("barrier");
      if (last[p[8]] != kNone && list[last[p[8]]].following != i) return fail("the next barrier with a number");
      last[p[8]] = i;
    }
    for (uint32_t l : last) if (l != kNone && list[l].following != kNone) return fail("the last barrier with a number");
    return schedule(list, queues, barrier_count);
  }

  bool schedule(const std::vector<Barrier>& list, std::vector<Queue>& queues, uint32_t barrier_count) {
    struct Real { uint32_t number = kNone, producers = 0, consumers = 0; };
    std::vector<Real> real(barrier_count);
    uint32_t set_up = 0;
    const uint64_t known = barrier_count == 64 ? ~0ull : (1ull << barrier_count) - 1;
    size_t left = 0;
    for (const Queue& q : queues) left += q.tasks.size();
    uint32_t idle = 0;
    while (left) {
      for (; set_up < list.size(); ++set_up, idle = 0) {
        Real& r = real[list[set_up].real];
        if (r.number != kNone && (r.producers || r.consumers)) break;
        r = {set_up, list[set_up].producers, list[set_up].consumers};
      }
      if (++idle > 4000) return fail("stuck");
      Queue& q = queues[next(static_cast<uint32_t>(queues.size()))];
      if (!q.running.empty() && next(2)) {  // one ends
        const size_t which = next(static_cast<uint32_t>(q.running.size()));
        const Running done = q.running[which];
        if (!done.early && !carry_out(done.task)) return false;
        for (uint64_t mask = done.task.update; mask; mask &= mask - 1) {
          Real& r = real[__builtin_ctzll(mask)];
          if (r.number == kNone || r.producers == 0) return fail("a barrier updated too often");
          --r.producers;
        }
        q.running.erase(q.running.begin() + static_cast<long>(which));
        --left, idle = 0;
        continue;
      }
      if (q.started == q.tasks.size() || q.running.size() >= q.at_once) continue;
      const Task& k = q.tasks[q.started];
      if ((k.wait | k.update) & ~known) return fail("a barrier that is not there");
      if (k.clean_after >= list.size() || k.start_after > list.size()) return fail("a task's place among the barriers");
      if (k.dpu && std::any_of(q.running.begin(), q.running.end(), [&](const Running& r) { return r.task.tile == k.tile; })) continue;
      bool ready = set_up >= k.start_after;
      for (uint64_t mask = k.wait; ready && mask; mask &= mask - 1) ready = real[__builtin_ctzll(mask)].producers == 0;
      if (!ready) continue;
      for (uint64_t mask = k.wait; mask; mask &= mask - 1) {
        Real& r = real[__builtin_ctzll(mask)];
        if (r.number == kNone || r.consumers == 0) return fail("a barrier waited for too often");
        --r.consumers;
      }
      const bool early = next(2);
      if (early && !carry_out(k)) return false;
      q.running.push_back({k, early});
      ++q.started, idle = 0;
    }
    for (const Real& r : real) if (r.number != kNone && (r.producers || r.consumers)) return fail("a barrier left over");
    return set_up == list.size() || fail("barriers never used");
  }
};
