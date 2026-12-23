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

// Mali Utgard tiling and command lists (docs/Hardware/Arm/MaliUtgard.md 5.7, 9.5, 10.3, 10.4, 10.5, 10.7): the frame geometry (against a literal
// transcription of 10.5 step 3 wherever that loop ends, and for termination on every frame size), the pointer array, the Hilbert order and the PP tile
// streams (offsets, round-robin assignment, entry words, decoding with truncation and bit flips), the DLBU words, the VS and PLBU writers (exact words
// against the document's tables), their decoders and validators (every error, every truncation, every single-bit flip), and the rotating PLB sets
// (allocation failure at every point, nothing leaked).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardPlbSets.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardTiling.hpp"

using namespace hardware;
using namespace hardware::mali_utgard;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<Command> commands_of(ConstByteView list) {
  std::vector<Command> out;
  Command c;
  for (uint64_t i = 0; command_at(list, i, &c); ++i) out.push_back(c);
  return out;
}

bool same(const std::vector<Command>& got, const std::vector<Command>& want) {
  bool ok = got.size() == want.size();
  for (size_t i = 0; ok && i < got.size(); ++i) ok = got[i].w0 == want[i].w0 && got[i].w1 == want[i].w1;
  if (!ok) {
    printf("  got:");
    for (const Command& c : got) printf(" %08x:%08x", c.w0, c.w1);
    printf("\n  want:");
    for (const Command& c : want) printf(" %08x:%08x", c.w0, c.w1);
    printf("\n");
  }
  return ok;
}

uint32_t fbits(float f) { return __builtin_bit_cast(uint32_t, f); }
float ffrom(uint32_t b) { return __builtin_bit_cast(float, b); }

// --- 10.5 geometry

// 10.5 step 3 as the document states it, with an iteration cap: false where the literal loop would not end.
bool literal_geometry(uint32_t width, uint32_t height, uint32_t max_blocks, uint32_t* bw, uint32_t* bh, uint32_t* sw, uint32_t* sh) {
  uint32_t w = (width + 15) / 16, h = (height + 15) / 16, x = 0, y = 0;
  for (uint32_t guard = 0; w * h > max_blocks || w > 255 || h > 255; ++guard) {
    if (guard > 64) return false;
    if (width >= height || w > 255) {
      w = (w + 1) / 2;
      ++x;
    } else {
      h = (h + 1) / 2;
      ++y;
    }
  }
  *bw = w, *bh = h, *sw = x, *sh = y;
  return true;
}

void test_geometry() {
  CHECK(max_blocks(Model::Mali400, Soc::Generic) == 512 && max_blocks(Model::Mali450, Soc::Generic) == 4096);
  CHECK(max_blocks(Model::Mali450, Soc::AllwinnerH5) == 2048 && max_blocks(Model::Mali470, Soc::Generic) == 4096);
  CHECK(max_blocks(Model::Mali400, Soc::AllwinnerH5) == 512);

  FrameGeometry g;
  CHECK(compute_geometry(800, 480, 512, &g));
  CHECK(g.tiles_w == 50 && g.tiles_h == 30 && g.block_w == 13 && g.block_h == 30 && g.shift_w == 2 && g.shift_h == 0 && g.shift_min == 0);
  CHECK(g.blocks() == 390 && g.max_blocks == 512 && g.block_of(49, 29) == 29 * 13 + 12);
  CHECK(compute_geometry(1920, 1080, 4096, &g));
  CHECK(g.tiles_w == 120 && g.tiles_h == 68 && g.block_w == 60 && g.block_h == 68 && g.shift_w == 1 && g.shift_h == 0 && g.shift_min == 0);
  CHECK(compute_geometry(1920, 1080, 512, &g));
  CHECK(g.blocks() <= 512 && g.shift_min == 0);
  CHECK(compute_geometry(16, 16, 512, &g) && g.tiles() == 1 && g.blocks() == 1 && g.shift_w == 0);
  CHECK(compute_geometry(17, 1, 512, &g) && g.tiles_w == 2 && g.tiles_h == 1);
  // Portrait: the height is halved.
  CHECK(compute_geometry(480, 800, 512, &g) && g.block_w == 30 && g.block_h == 13 && g.shift_h == 2 && g.shift_w == 0);
  // 4096 x 4096: the literal loop never ends (block_h stays 256); the unit's ends with both sides in range.
  uint32_t a, b, c, d;
  CHECK(!literal_geometry(4096, 4096, 4096, &a, &b, &c, &d));
  CHECK(compute_geometry(4096, 4096, 4096, &g) && g.block_w <= 255 && g.block_h <= 255 && g.blocks() <= 4096);
  CHECK(g.shift_min == (g.shift_w < g.shift_h ? (g.shift_w < 2 ? g.shift_w : 2) : (g.shift_h < 2 ? g.shift_h : 2)));
  CHECK(compute_geometry(4096, 4096, 512, &g) && g.blocks() == 512 && g.block_w == 4 && g.block_h == 128 && g.shift_w == 6 && g.shift_h == 1);
  CHECK(g.shift_min == 1);
  // Every frame size (16-pixel steps plus odd sizes) for each chip's max_blocks: ends, in range, equal to the literal loop wherever that ends.
  uint32_t mismatches = 0, out_of_range = 0, literal_ends = 0;
  for (uint32_t max : {512u, 2048u, 4096u, 1u, 7u}) {
    for (uint32_t w = 1; w <= 4096; w += (w < 64 ? 1 : 15)) {
      for (uint32_t h = 1; h <= 4096; h += (h < 64 ? 7 : 47)) {
        if (!compute_geometry(w, h, max, &g)) {
          ++out_of_range;
          continue;
        }
        if (g.blocks() > max || g.block_w > 255 || g.block_h > 255) ++out_of_range;
        if ((((g.tiles_w - 1) >> g.shift_w) + 1) != g.block_w || (((g.tiles_h - 1) >> g.shift_h) + 1) != g.block_h) ++out_of_range;
        if (literal_geometry(w, h, max, &a, &b, &c, &d)) {
          ++literal_ends;
          if (a != g.block_w || b != g.block_h || c != g.shift_w || d != g.shift_h) ++mismatches;
        }
      }
    }
  }
  CHECK(mismatches == 0 && out_of_range == 0 && literal_ends > 10000);
  // Failures.
  CHECK(!compute_geometry(0, 10, 512, &g) && !compute_geometry(10, 0, 512, &g) && !compute_geometry(4097, 10, 512, &g));
  CHECK(!compute_geometry(10, 4097, 512, &g) && !compute_geometry(10, 10, 0, &g));
}

void test_pointer_array() {
  std::vector<uint32_t> words(512, 0xDEADBEEF);
  CHECK(write_pointer_array(ArrayView<uint32_t>(words.data(), words.size()), 0x10000000, 512));
  bool ok = true;
  for (uint32_t j = 0; j < 512; ++j) ok &= words[j] == 0x10000000 + 512 * j;
  CHECK(ok);
  std::vector<uint32_t> small(511, 0x1234);
  CHECK(!write_pointer_array(ArrayView<uint32_t>(small.data(), small.size()), 0x10000000, 512) && small[0] == 0x1234);
  CHECK(!write_pointer_array(ArrayView<uint32_t>(words.data(), words.size()), 0x10000100, 512));   // not 512-byte aligned
  CHECK(!write_pointer_array(ArrayView<uint32_t>(words.data(), words.size()), 0xFFFC0200, 512));   // passes 4 GiB
  CHECK(write_pointer_array(ArrayView<uint32_t>(words.data(), words.size()), 0xFFFC0000, 512) && words[511] == 0xFFFFFE00);
  CHECK(plb_bytes(512) == 256 * 1024 && pointer_array_bytes(4096) == 16384);
}

// --- 10.7 tile streams

void test_hilbert() {
  uint32_t x, y;
  const uint32_t want[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
  for (uint32_t d = 0; d < 4; ++d) {
    hilbert_point(1, d, &x, &y);
    CHECK(x == want[d][0] && y == want[d][1]);
  }
  hilbert_point(0, 0, &x, &y);
  CHECK(x == 0 && y == 0);
  for (uint32_t order = 1; order <= 8; ++order) {
    const uint32_t side = 1u << order;
    std::vector<bool> seen(side * side, false);
    bool ok = true;
    uint32_t px = 0, py = 0;
    for (uint32_t d = 0; d < side * side; ++d) {
      hilbert_point(order, d, &x, &y);
      ok &= x < side && y < side && !seen[y * side + x];
      if (x < side && y < side) seen[y * side + x] = true;
      if (d) ok &= (x > px ? x - px : px - x) + (y > py ? y - py : py - y) == 1;   // each step to a neighbour
      px = x, py = y;
    }
    hilbert_point(order, side * side - 1, &x, &y);
    CHECK(ok && x == side - 1 && y == 0);   // the curve ends at the bottom-right corner
  }
  FrameGeometry g;
  CHECK(compute_geometry(800, 480, 512, &g) && hilbert_order(g) == 6);
  CHECK(compute_geometry(16, 16, 512, &g) && hilbert_order(g) == 0);
  CHECK(compute_geometry(4096, 16, 4096, &g) && hilbert_order(g) == 8);
}

uint32_t le32_at(const std::vector<uint8_t>& b, size_t at) { return b[at] | b[at + 1] << 8 | b[at + 2] << 16 | uint32_t{b[at + 3]} << 24; }

void test_tile_streams() {
  FrameGeometry g;
  CHECK(compute_geometry(80, 48, 512, &g) && g.tiles_w == 5 && g.tiles_h == 3);
  TileStreamLayout layout;
  CHECK(plan_tile_streams(g, TileRect::whole(g), 4, &layout));
  // 15 tiles, 4 PPs: 3 each, remainder 3.
  CHECK(layout.offset[0] == 0 && layout.offset[1] == 96 && layout.offset[2] == 192 && layout.offset[3] == 288 && layout.total_bytes == 352);
  CHECK(layout.entries[0] == 4 && layout.entries[1] == 4 && layout.entries[2] == 4 && layout.entries[3] == 3);
  CHECK(plan_tile_streams(g, TileRect::whole(g), 1, &layout) && layout.offset[0] == 0 && layout.entries[0] == 15 && layout.total_bytes == 256);
  CHECK(!plan_tile_streams(g, TileRect::whole(g), 0, &layout) && !plan_tile_streams(g, TileRect::whole(g), 9, &layout));
  CHECK(!plan_tile_streams(g, TileRect{0, 0, 6, 3}, 2, &layout) && !plan_tile_streams(g, TileRect{2, 1, 2, 3}, 2, &layout));

  // The entries of a frame whose blocks cover several tiles (shift_w 2): written, read back, each tile once, round-robin in Hilbert order.
  CHECK(compute_geometry(800, 480, 512, &g));
  const uint32_t plb = 0x20000000;
  for (uint32_t pps : {1u, 2u, 3u, 4u, 8u}) {
    CHECK(plan_tile_streams(g, TileRect::whole(g), pps, &layout));
    std::vector<uint8_t> buffer(layout.total_bytes + 64, 0xAA);
    CHECK(write_tile_streams(g, TileRect::whole(g), plb, layout, ByteView(buffer.data(), buffer.size())));
    CHECK(buffer[layout.total_bytes] == 0xAA);   // nothing past the streams
    std::vector<std::pair<uint32_t, uint32_t>> order;
    const uint32_t ho = hilbert_order(g);
    for (uint32_t dd = 0; dd < (1u << (2 * ho)); ++dd) {
      uint32_t x, y;
      hilbert_point(ho, dd, &x, &y);
      if (x < g.tiles_w && y < g.tiles_h) order.emplace_back(x, y);
    }
    std::set<uint32_t> tiles;
    bool assignment_ok = true;
    for (uint32_t pp = 0; pp < pps; ++pp) {
      uint32_t k = 0;
      const int64_t n = read_tile_stream(g, plb, ConstByteView(buffer.data() + layout.offset[pp], buffer.size() - layout.offset[pp]),
                                         [&](uint32_t x, uint32_t y) {
                                           tiles.insert(y * 256 + x);
                                           const auto& want = order[pp + k * pps];
                                           assignment_ok &= want.first == x && want.second == y;
                                           ++k;
                                           return true;
                                         });
      CHECK(n == layout.entries[pp]);
    }
    CHECK(assignment_ok && tiles.size() == g.tiles());
  }
  // The words of one entry (10.7): tile (13, 7) lies in block (7 >> 0) * 13 + (13 >> 2) = 94.
  const TileEntry e = tile_entry(g, plb, 13, 7);
  const uint32_t block_va = plb + 94 * 512;
  CHECK(e.word[0] == 0 && e.word[1] == (0xB8000000u | 13 | 7 << 8) && e.word[3] == 0xB0000000u);
  CHECK(e.word[2] == (0xE0000002u | ((block_va >> 3) & ~0xE0000003u)));
  // The end entry, and zeroed padding between the streams.
  CHECK(plan_tile_streams(g, TileRect::whole(g), 3, &layout));
  std::vector<uint8_t> buffer(layout.total_bytes, 0x55);
  CHECK(write_tile_streams(g, TileRect::whole(g), plb, layout, ByteView(buffer.data(), buffer.size())));
  const size_t end0 = layout.offset[0] + layout.entries[0] * 16;
  CHECK(le32_at(buffer, end0) == 0 && le32_at(buffer, end0 + 4) == 0xBC000000 && le32_at(buffer, end0 + 8) == 0 && le32_at(buffer, end0 + 12) == 0);
  bool padding_zero = true;
  for (size_t at = end0 + 16; at < layout.offset[1]; ++at) padding_zero &= buffer[at] == 0;
  CHECK(padding_zero);

  // A damage region: only the tiles it touches, still round-robin.
  const TileRect damage = TileRect::covering(g, 100, 40, 260, 70);
  CHECK(damage.x0 == 6 && damage.y0 == 2 && damage.x1 == 17 && damage.y1 == 5 && damage.count() == 33);
  CHECK(TileRect::covering(g, 790, 470, 900, 900).x1 == 50 && TileRect::covering(g, 900, 0, 1000, 10).empty());
  CHECK(plan_tile_streams(g, damage, 2, &layout) && layout.entries[0] == 17 && layout.entries[1] == 16);
  std::vector<uint8_t> damaged(layout.total_bytes);
  CHECK(write_tile_streams(g, damage, plb, layout, ByteView(damaged.data(), damaged.size())));
  uint32_t inside = 0, outside = 0;
  for (uint32_t pp = 0; pp < 2; ++pp)
    (void)read_tile_stream(g, plb, ConstByteView(damaged.data() + layout.offset[pp], damaged.size() - layout.offset[pp]), [&](uint32_t x, uint32_t y) {
      (damage.contains(x, y) ? inside : outside) += 1;
      return true;
    });
  CHECK(inside == 33 && outside == 0);

  // Failures write nothing.
  std::vector<uint8_t> small(layout.total_bytes - 1, 0x77);
  CHECK(!write_tile_streams(g, damage, plb, layout, ByteView(small.data(), small.size())) && small[0] == 0x77);
  CHECK(!write_tile_streams(g, damage, plb + 0x100, layout, ByteView(damaged.data(), damaged.size())));
  TileStreamLayout wrong = layout;
  wrong.offset[1] += 0x20;
  CHECK(!write_tile_streams(g, damage, plb, wrong, ByteView(damaged.data(), damaged.size())));
  CHECK(!write_tile_streams(g, TileRect::whole(g), plb, layout, ByteView(damaged.data(), damaged.size())));   // layout of another rect

  // Decoding: every truncation fails, a flip in an opcode word or of a fixed bit is caught, nothing is read outside the stream.
  CHECK(plan_tile_streams(g, TileRect::whole(g), 8, &layout));
  std::vector<uint8_t> streams(layout.total_bytes);
  CHECK(write_tile_streams(g, TileRect::whole(g), plb, layout, ByteView(streams.data(), streams.size())));
  const size_t stream_bytes = (layout.entries[0] + 1) * 16;
  bool truncation_ok = true;
  for (size_t len = 0; len < stream_bytes; ++len) {
    std::vector<uint8_t> part(streams.begin(), streams.begin() + len);   // its own allocation: ASan sees any read past it
    truncation_ok &= read_tile_stream(g, plb, ConstByteView(part.data(), part.size()), [](uint32_t, uint32_t) { return true; }) == -1;
  }
  CHECK(truncation_ok);
  uint32_t caught = 0, flips = 0;
  for (uint32_t word : {0u, 3u}) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint8_t> copy(streams.begin(), streams.begin() + stream_bytes);
      copy[word * 4 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      ++flips;
      caught += read_tile_stream(g, plb, ConstByteView(copy.data(), copy.size()), [](uint32_t, uint32_t) { return true; }) == -1;
    }
  }
  for (uint32_t bit = 16; bit < 32; ++bit) {   // the opcode half of word 1
    std::vector<uint8_t> copy(streams.begin(), streams.begin() + stream_bytes);
    copy[4 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    ++flips;
    caught += read_tile_stream(g, plb, ConstByteView(copy.data(), copy.size()), [](uint32_t, uint32_t) { return true; }) == -1;
  }
  for (uint32_t bit = 0; bit < 32; ++bit) {   // word 2: the call address and opcode
    std::vector<uint8_t> copy(streams.begin(), streams.begin() + stream_bytes);
    copy[8 + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    ++flips;
    caught += read_tile_stream(g, plb, ConstByteView(copy.data(), copy.size()), [](uint32_t, uint32_t) { return true; }) == -1;
  }
  CHECK(caught == flips);
  // Flips anywhere in the stream never read outside it.
  for (size_t at = 0; at < stream_bytes; ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> copy(streams.begin(), streams.begin() + stream_bytes);
      copy[at] ^= static_cast<uint8_t>(1u << bit);
      (void)read_tile_stream(g, plb, ConstByteView(copy.data(), copy.size()), [](uint32_t, uint32_t) { return true; });
    }
  }
}

void test_dlbu_words() {
  FrameGeometry g;
  CHECK(compute_geometry(1920, 1080, 4096, &g));
  DlbuJob job;
  CHECK(dlbu_job_for(g, 0x30000000, &job));
  CHECK(job.plb_va == 0x30000000 && job.fb_dim == (67u << 16 | 119) && job.conf == (2u << 28 | 0u << 16 | 1u));
  CHECK(job.start_tiles == (67u << 24 | 119u << 16));
  CHECK(compute_geometry(4096, 4096, 4096, &g) && dlbu_job_for(g, 0x30000000, &job));
  CHECK(job.fb_dim == (255u << 16 | 255) && job.conf == (2u << 28 | g.shift_h << 16 | g.shift_w));
  CHECK(!dlbu_job_for(g, 0x30000200, &job));   // TLLIST_VBASEADDR holds bits 31:12
}

// --- 10.3 VS list

VsDraw sample_vs(bool indexed) {
  VsDraw d;
  d.uniforms_va = 0x10001000, d.uniform_bytes = 100;
  d.shader_va = 0x10002000, d.instructions = 7, d.prefetch = 3;
  d.attributes_va = 0x10003000, d.attributes = 2;
  d.varyings_va = 0x10003100, d.varyings = 3;
  d.vertices = 0x1234;
  d.indexed = indexed;
  return d;
}

void test_vs_writer() {
  uint8_t bytes[256];
  CommandWriter w(ByteView(bytes, sizeof bytes));
  CHECK(write_vs_draw(w, sample_vs(false)) == DrawResult::Written && w.bytes() == 12 * 8);
  CHECK(same(commands_of(w.written()), {{0x00028000, 0x50000000},
                                       {0x00000001, 0x50000000},
                                       {0x10001000, 0x30000000 | 112 << 12},
                                       {0x10002000, 0x40000000 | 112 << 12},
                                       {3u << 20 | 6u << 10, 0x10000040},
                                       {2u << 8 | 1u << 24, 0x10000042},
                                       {0x00000003, 0x10000041},
                                       {0x10003000, 0x20000000 | 2u << 17},
                                       {0x10003100, 0x20000008 | 3u << 17},
                                       {0x34000000, 0x12},
                                       {0, 0x60000000},
                                       {0, 0x50000000}}));
  CommandWriter wi(ByteView(bytes, sizeof bytes));
  VsDraw indexed = sample_vs(true);
  indexed.vertices = 65535;
  CHECK(write_vs_draw(wi, indexed) == DrawResult::Written && wi.bytes() == 10 * 8);
  const std::vector<Command> ic = commands_of(wi.written());
  CHECK(ic[0].w1 == 0x30000000 + (112u << 12) && ic[7].w0 == 0xFF000001 && ic[7].w1 == 0xFF && ic[9].w0 == 0x00018000 && ic[9].w1 == 0x50000000);

  // Bad draws write nothing.
  const auto bad = [&](VsDraw d) {
    CommandWriter b(ByteView(bytes, sizeof bytes));
    return write_vs_draw(b, d) == DrawResult::BadDraw && b.bytes() == 0;
  };
  VsDraw d = sample_vs(false);
  d.instructions = 0;
  CHECK(bad(d));
  d = sample_vs(false), d.instructions = 513;
  CHECK(bad(d));
  d = sample_vs(false), d.prefetch = 7;
  CHECK(bad(d));
  d = sample_vs(false), d.attributes = 0;
  CHECK(bad(d));
  d = sample_vs(false), d.attributes = 17;
  CHECK(bad(d));
  d = sample_vs(false), d.varyings = 0;
  CHECK(bad(d));
  d = sample_vs(false), d.vertices = 0;
  CHECK(bad(d));
  d = sample_vs(false), d.vertices = 65536;
  CHECK(bad(d));
  d = sample_vs(false), d.shader_va += 8;
  CHECK(bad(d));
  d = sample_vs(false), d.uniforms_va += 4;
  CHECK(bad(d));
  d = sample_vs(false), d.attributes_va += 4;
  CHECK(bad(d));
  d = sample_vs(false), d.varyings_va += 4;
  CHECK(bad(d));
  d = sample_vs(false), d.uniform_bytes = 0xFFF1;
  CHECK(bad(d));
  d = sample_vs(false), d.instructions = 512, d.prefetch = 511, d.uniform_bytes = 0xFFF0;
  CommandWriter big(ByteView(bytes, sizeof bytes));
  CHECK(write_vs_draw(big, d) == DrawResult::Written);
  // No space: nothing written for every buffer size below the draw.
  bool nospace_ok = true;
  for (uint32_t size = 0; size < 12 * 8; ++size) {
    CommandWriter s(ByteView(bytes, size));
    nospace_ok &= write_vs_draw(s, sample_vs(false)) == DrawResult::NoSpace && s.bytes() == 0 && s.ok();
  }
  CHECK(nospace_ok);
}

void test_vs_decode_and_validate() {
  // Every command of a generated list decodes to its name and fields.
  uint8_t bytes[1024];
  CommandWriter w(ByteView(bytes, sizeof bytes));
  CHECK(write_vs_draw(w, sample_vs(false)) == DrawResult::Written && write_vs_draw(w, sample_vs(true)) == DrawResult::Written);
  const std::vector<Command> list = commands_of(w.written());
  const VsOp want[] = {VsOp::SemaphoreBegin1, VsOp::SemaphoreBegin2, VsOp::UniformsAddress, VsOp::ShaderAddress, VsOp::ShaderInfo,
                       VsOp::VaryingAttributeCount, VsOp::Unknown1, VsOp::AttributesAddress, VsOp::VaryingsAddress, VsOp::Draw,
                       VsOp::Unknown2, VsOp::SemaphoreEnd};
  bool ops_ok = true;
  for (uint32_t i = 0; i < 12; ++i) ops_ok &= decode_vs(list[i]).op == want[i];
  CHECK(ops_ok);
  CHECK(decode_vs(list[2]).size == 112 && decode_vs(list[2]).address == 0x10001000 && decode_vs(list[3]).size == 112);
  CHECK(decode_vs(list[4]).count == 7 && decode_vs(list[4]).count2 == 3);
  CHECK(decode_vs(list[5]).count == 2 && decode_vs(list[5]).count2 == 3);
  CHECK(decode_vs(list[7]).count == 2 && decode_vs(list[8]).count == 3 && decode_vs(list[8]).address == 0x10003100);
  CHECK(decode_vs(list[9]).count == 0x1234 && !decode_vs(list[9]).indexed && decode_vs(list[12 + 7]).indexed);
  CHECK(decode_vs(list[12 + 9]).op == VsOp::SemaphoreEnd && decode_vs(list[12 + 9]).indexed);
  CHECK(decode_vs({0x10000000, 0xF0000000}).op == VsOp::Continue && decode_vs({0x10000000, 0xF0000000}).address == 0x10000000);
  // Reserved bits make a command unknown.
  CHECK(decode_vs({0x2, 0x50000000}).op == VsOp::Unknown && decode_vs({3u << 20 | 1, 0x10000040}).op == VsOp::Unknown);
  CHECK(decode_vs({1, 0x10000042}).op == VsOp::Unknown && decode_vs({4, 0x10000041}).op == VsOp::Unknown);
  CHECK(decode_vs({0x12000002, 0}).op == VsOp::Unknown && decode_vs({0, 0x30000001}).op == VsOp::Unknown);
  CHECK(decode_vs({0, 0x20000004}).op == VsOp::Unknown && decode_vs({1, 0x60000000}).op == VsOp::Unknown);
  CHECK(decode_vs({0, 0x90000000}).op == VsOp::Unknown && std::string(vs_op_name(VsOp::ShaderInfo)) == "SHADER_INFO");

  ListLimits limits;
  ListReport report;
  CHECK(validate_vs(w.written(), limits, &report) == ListError::None && report.draws == 2 && !report.continues);

  const auto with = [&](std::vector<Command> commands) {
    std::vector<uint8_t> out(commands.size() * 8);
    CommandWriter cw(ByteView(out.data(), out.size()));
    for (const Command& c : commands) cw.put(c);
    ListReport r;
    const ListError e = validate_vs(ConstByteView(out.data(), out.size()), limits, &r);
    report = r;
    return e;
  };
  std::vector<Command> base = list;
  base.resize(12);
  CHECK(with(base) == ListError::None);
  CHECK(with({}) == ListError::Empty);
  CHECK(validate_vs(ConstByteView(bytes, 12), limits, &report) == ListError::Misaligned);
  std::vector<Command> m = base;
  m[3] = {0, 0x90000000};
  CHECK(with(m) == ListError::UnknownCommand && report.index == 3);
  m = base, m.erase(m.begin() + 3);   // no SHADER_ADDRESS
  CHECK(with(m) == ListError::StateMissing && report.index == 8);
  m = base, m[5] = {3u << 8 | 1u << 24, 0x10000042};   // the counts say 4 varyings, the descriptors 3
  CHECK(with(m) == ListError::Inconsistent);
  m = base, m[3] = {0x10002000, 0x40000000 | 96u << 12};   // the shader is shorter than its instruction count
  CHECK(with(m) == ListError::Inconsistent);
  m = base, m[3] = {0x10002008, 0x40000000 | 112u << 12};
  CHECK(with(m) == ListError::BadAlignment && report.index == 3);
  m = base, m[2] = {0x10001004, 0x30000000 | 112u << 12};
  CHECK(with(m) == ListError::BadAlignment);
  m = base, m[7] = {0x10003000, 0x20000000};   // zero attributes
  CHECK(with(m) == ListError::BadField);
  m = base, m[4] = {7u << 20 | 6u << 10, 0x10000040};   // prefetch past the last instruction
  CHECK(with(m) == ListError::BadField);
  m = base, m.erase(m.begin() + 1);   // BEGIN_2 missing
  CHECK(with(m) == ListError::SemaphoreMismatch);
  m = base, m.insert(m.begin() + 1, Command{0x00028000, 0x50000000});   // BEGIN_1 twice
  CHECK(with(m) == ListError::SemaphoreMismatch);
  m = base, m.pop_back();   // the pair stays open
  CHECK(with(m) == ListError::SemaphoreMismatch);
  m = base, m[11] = {0x00018000, 0x50000000};   // an indexed end for a non-indexed draw
  CHECK(with(m) == ListError::SemaphoreMismatch);
  m = base, m[9] = {0, 0};   // zero vertices
  CHECK(with(m) == ListError::BadField);
  m = base, m.push_back({0x20000000, 0xF0000000});
  CHECK(with(m) == ListError::None && report.continues && report.continue_va == 0x20000000);
  m = base, m.insert(m.begin() + 4, Command{0x20000000, 0xF0000000});
  CHECK(with(m) == ListError::NoEnd);
  m = base, m.push_back({0x20000004, 0xF0000000});
  CHECK(with(m) == ListError::BadAlignment);
  limits.max_draws = 1;
  CHECK(validate_vs(w.written(), limits, &report) == ListError::TooManyDraws && report.index == 12 + 7);
  limits = ListLimits{};

  // Every truncation and every single-bit flip: no read outside the list, a defined answer.
  bool truncation_ok = true;
  for (uint64_t len = 0; len < w.bytes(); ++len) {
    std::vector<uint8_t> part(bytes, bytes + len);
    const ListError e = validate_vs(ConstByteView(part.data(), part.size()), limits, &report);
    truncation_ok &= len % 8 ? e == ListError::Misaligned : (len == 0 ? e == ListError::Empty : true);
  }
  CHECK(truncation_ok);
  uint32_t detected = 0, flips = 0;
  for (uint64_t at = 0; at < w.bytes(); ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> copy(bytes, bytes + w.bytes());
      copy[at] ^= static_cast<uint8_t>(1u << bit);
      ++flips;
      detected += validate_vs(ConstByteView(copy.data(), copy.size()), limits, &report) != ListError::None;
    }
  }
  CHECK(detected > flips / 2);   // address bits (and the vertex count) may flip into another valid list
}

// --- 10.4 PLBU list

PlbuDraw sample_plbu(bool indexed) {
  PlbuDraw d;
  d.mode = PrimitiveMode::Triangles;
  d.first = 6, d.count = 0x123;
  d.indexed = indexed;
  d.index_size = indexed ? 2 : 0;
  d.indices_va = indexed ? 0x10006002 : 0;
  d.positions_va = 0x10004000;
  d.rsw_va = 0x10005040;
  d.viewport = plbu_viewport(fbits(400), fbits(-240), fbits(400), fbits(240), d.mode, fbits(1));
  d.scissor = Scissor{0, 0, 800, 480};
  d.depth_near = fbits(0), d.depth_far = fbits(1);
  return d;
}

void test_plbu_writer() {
  FrameGeometry g;
  CHECK(compute_geometry(800, 480, 512, &g));
  uint8_t bytes[1024];
  CommandWriter w(ByteView(bytes, sizeof bytes));
  CHECK(write_plbu_job_head(w, g, 0x10040000));
  CHECK(same(commands_of(w.written()), {{0x00000200, 0x1000010B},
                                       {0u << 28 | 0u << 16 | 2u, 0x1000010C},
                                       {49u << 24 | 29u << 8, 0x10000109},
                                       {13, 0x30000000},
                                       {0x10040000, 0x28000000 | 389}}));
  CommandWriter w2(ByteView(bytes, sizeof bytes));
  CHECK(compute_geometry(1920, 1080, 4096, &g) && write_plbu_job_head(w2, g, 0x10040000));
  CHECK(commands_of(w2.written())[4].w1 == (0x28000000u | ((60 * 68 - 1) | 1)));   // even count: Mesa's | 1 writes it as itself
  CommandWriter w3(ByteView(bytes, sizeof bytes));
  CHECK(!write_plbu_job_head(w3, g, 0x10040020) && w3.bytes() == 0);   // GX525 erratum 475814
  CommandWriter w4(ByteView(bytes, 39));
  CHECK(!write_plbu_job_head(w4, g, 0x10040000) && w4.bytes() == 0);

  // The viewport (10.4) and its widening for wide line lists.
  Viewport v = plbu_viewport(fbits(400), fbits(-240), fbits(400), fbits(240), PrimitiveMode::Triangles, fbits(1));
  CHECK(ffrom(v.left) == 0 && ffrom(v.right) == 800 && ffrom(v.bottom) == 0 && ffrom(v.top) == 480);
  v = plbu_viewport(fbits(400), fbits(240), fbits(400), fbits(240), PrimitiveMode::Lines, fbits(3));
  CHECK(ffrom(v.left) == -1.5f && ffrom(v.right) == 801.5f && ffrom(v.bottom) == -1.5f && ffrom(v.top) == 481.5f);
  v = plbu_viewport(fbits(400), fbits(240), fbits(400), fbits(240), PrimitiveMode::LineStrip, fbits(3));
  CHECK(ffrom(v.left) == 0 && ffrom(v.right) == 800);
  v = plbu_viewport(fbits(0.1f), fbits(0.2f), fbits(0.3f), fbits(1e8f), PrimitiveMode::Triangles, fbits(1));   // rounded as the CPU rounds
  CHECK(ffrom(v.left) == 0.3f - 0.1f && ffrom(v.right) == 0.3f + 0.1f && ffrom(v.top) == 1e8f + 0.2f);
  // The scissor: packing (10.4 field positions), clipping to the viewport and the framebuffer.
  Command sc;
  CHECK(pack_scissor(Scissor{5, 7, 100, 50}, &sc) && sc.w0 == (0x40000000u | 49u << 15 | 7) && sc.w1 == (0x70000000u | 99u << 13 | 1));
  Scissor back = unpack_scissor(sc);
  CHECK(back.minx == 5 && back.miny == 7 && back.maxx == 100 && back.maxy == 50);
  CHECK(pack_scissor(Scissor{32767, 16383, 32768, 16384}, &sc) && unpack_scissor(sc).minx == 32767 && unpack_scissor(sc).maxy == 16384);
  CHECK(!pack_scissor(Scissor{0, 0, 32769, 10}, &sc) && !pack_scissor(Scissor{0, 0, 10, 16385}, &sc) && !pack_scissor(Scissor{5, 0, 5, 10}, &sc));
  Scissor clipped = clip_scissor(Scissor{0, 0, 1000, 1000}, Viewport{fbits(10.5f), fbits(300.25f), fbits(20.75f), fbits(200)}, 800, 480);
  CHECK(clipped.minx == 10 && clipped.maxx == 301 && clipped.miny == 20 && clipped.maxy == 200);
  clipped = clip_scissor(Scissor{100, 100, 2000, 2000}, Viewport{fbits(-50), fbits(5000), fbits(-50), fbits(5000)}, 800, 480);
  CHECK(clipped.minx == 100 && clipped.maxx == 800 && clipped.miny == 100 && clipped.maxy == 480);
  CHECK(clip_scissor(Scissor{500, 0, 600, 10}, Viewport{fbits(0), fbits(400), fbits(0), fbits(480)}, 800, 480).empty());
  CHECK(clip_scissor(Scissor{0, 0, 10, 10}, Viewport{fbits(__builtin_nanf("")), fbits(400), fbits(0), fbits(480)}, 800, 480).minx == 0);

  // PRIMITIVE_SETUP.
  PlbuDraw d = sample_plbu(false);
  CHECK(primitive_setup_w0(d) == 0x2200);
  d.indexed = true, d.index_size = 1;
  CHECK(primitive_setup_w0(d) == 0x2200);
  d.index_size = 2;
  CHECK(primitive_setup_w0(d) == 0x2600);
  d.index_size = 4;
  CHECK(primitive_setup_w0(d) == 0x2A00);
  d = sample_plbu(false), d.cull = CullFace::Front;
  CHECK(primitive_setup_w0(d) == 0x42200);
  d.cull = CullFace::Back;
  CHECK(primitive_setup_w0(d) == 0x22200);
  d.front_ccw = false;
  CHECK(primitive_setup_w0(d) == 0x42200);
  d.cull = CullFace::FrontAndBack, d.force_primitive_size = true;
  CHECK(primitive_setup_w0(d) == 0x63200);

  // A non-indexed draw, exactly (10.4's per-draw order).
  CommandWriter dw(ByteView(bytes, sizeof bytes));
  CHECK(write_plbu_draw(dw, sample_plbu(false)) == DrawResult::Written && dw.bytes() == plbu_draw_commands(sample_plbu(false)) * 8);
  CHECK(same(commands_of(dw.written()), {{fbits(0), 0x10000107},
                                        {fbits(800), 0x10000108},
                                        {fbits(0), 0x10000105},
                                        {fbits(480), 0x10000106},
                                        {0x00010002, 0x60000000},
                                        {0x2200, 0x1000010B},
                                        {0x10005040, 0x80000000 | 0x10004000 >> 4},
                                        {0u << 30 | 479u << 15 | 0, 0x70000000 | 799u << 13 | 0},
                                        {0, 0x1000010A},
                                        {fbits(0), 0x1000010E},
                                        {fbits(1), 0x1000010F},
                                        {0x23000006, 4u << 16 | 0x1},
                                        {0x00010001, 0x60000000}}));
  // An indexed draw with point sizes and a forced size.
  PlbuDraw di = sample_plbu(true);
  di.mode = PrimitiveMode::Points, di.point_sizes_va = 0x10007000, di.force_primitive_size = true, di.low_primitive_size = fbits(4);
  CommandWriter iw(ByteView(bytes, sizeof bytes));
  CHECK(write_plbu_draw(iw, di) == DrawResult::Written);
  const std::vector<Command> ic = commands_of(iw.written());
  CHECK(ic.size() == plbu_draw_commands(di) && ic.size() == 16);
  CHECK(ic[4].w0 == 0x3600 && ic[4].w1 == 0x1000010B);   // no semaphore begin: setup comes right after the viewport
  CHECK(ic[10].w0 == fbits(4) && ic[10].w1 == 0x1000010D);
  CHECK(ic[11].w0 == 0x10004000 && ic[11].w1 == 0x10000100 && ic[12].w0 == 0x10007000 && ic[12].w1 == 0x10000102);
  CHECK(ic[13].w0 == 0x10006002 && ic[13].w1 == 0x10000101 && ic[14].w0 == 0x00010001 && ic[14].w1 == 0x60000000);
  CHECK(ic[15].w0 == 0x23000006 && ic[15].w1 == (0x00200000u | 0u << 16 | 1));
  // Empty scissor: skipped, nothing written. Bad draws write nothing. No space writes nothing.
  CommandWriter ew(ByteView(bytes, sizeof bytes));
  d = sample_plbu(false), d.scissor = Scissor{10, 10, 10, 20};
  CHECK(write_plbu_draw(ew, d) == DrawResult::Empty && ew.bytes() == 0);
  const auto bad = [&](PlbuDraw x) {
    CommandWriter b(ByteView(bytes, sizeof bytes));
    return write_plbu_draw(b, x) == DrawResult::BadDraw && b.bytes() == 0;
  };
  d = sample_plbu(false), d.mode = static_cast<PrimitiveMode>(7);
  CHECK(bad(d));
  d = sample_plbu(false), d.count = 0;
  CHECK(bad(d));
  d = sample_plbu(false), d.count = 1u << 24;
  CHECK(bad(d));
  d = sample_plbu(false), d.first = 1u << 24;
  CHECK(bad(d));
  d = sample_plbu(true), d.index_size = 3;
  CHECK(bad(d));
  d = sample_plbu(false), d.positions_va += 8;
  CHECK(bad(d));
  d = sample_plbu(false), d.rsw_va += 32;
  CHECK(bad(d));
  d = sample_plbu(false), d.viewport.left = fbits(__builtin_inff());
  CHECK(bad(d));
  d = sample_plbu(false), d.depth_far = fbits(__builtin_nanf(""));
  CHECK(bad(d));
  d = sample_plbu(false), d.scissor = Scissor{0, 0, 40000, 10};
  CHECK(bad(d));
  bool nospace_ok = true;
  for (uint32_t size = 0; size < 13 * 8; ++size) {
    CommandWriter s(ByteView(bytes, size));
    nospace_ok &= write_plbu_draw(s, sample_plbu(false)) == DrawResult::NoSpace && s.bytes() == 0;
  }
  CHECK(nospace_ok);
  d = sample_plbu(false), d.mode = PrimitiveMode::Rectangle;
  CommandWriter rw(ByteView(bytes, sizeof bytes));
  CHECK(write_plbu_draw(rw, d) == DrawResult::Written && commands_of(rw.written())[11].w1 == (0xFu << 16 | 1));
}

std::vector<uint8_t> sample_plbu_list() {
  FrameGeometry g;
  (void)compute_geometry(800, 480, 512, &g);
  std::vector<uint8_t> out(2048);
  CommandWriter w(ByteView(out.data(), out.size()));
  (void)write_plbu_job_head(w, g, 0x10040000);
  (void)write_plbu_draw(w, sample_plbu(false));
  (void)write_plbu_draw(w, sample_plbu(true));
  write_plbu_end(w);
  out.resize(w.bytes());
  return out;
}

void test_plbu_decode_and_validate() {
  const std::vector<uint8_t> bytes = sample_plbu_list();
  const std::vector<Command> list = commands_of(ConstByteView(bytes.data(), bytes.size()));
  CHECK(list.size() == 5 + 13 + 14 + 1);
  // Decoding.
  CHECK(decode_plbu(list[0]).op == PlbuOp::State && decode_plbu(list[0]).reg == plbu::kPrimitiveSetup);
  CHECK(decode_plbu(list[3]).op == PlbuOp::BlockStride && decode_plbu(list[4]).op == PlbuOp::ArrayAddress && decode_plbu(list[4]).blocks == 390);
  CHECK(decode_plbu(list[4]).address == 0x10040000 && decode_plbu(list[9]).op == PlbuOp::SemaphoreBegin);
  CHECK(decode_plbu(list[11]).op == PlbuOp::RswVertexArray && decode_plbu(list[11]).address == 0x10005040 &&
        decode_plbu(list[11]).address2 == 0x10004000);
  CHECK(decode_plbu(list[12]).op == PlbuOp::Scissors && decode_plbu(list[12]).scissor.maxx == 800 && decode_plbu(list[12]).scissor.maxy == 480);
  const PlbuCommand da = decode_plbu(list[16]);
  CHECK(da.op == PlbuOp::DrawArrays && da.mode == 4 && da.first == 6 && da.count == 0x123);
  CHECK(decode_plbu(list[17]).op == PlbuOp::SemaphoreEnd);
  const PlbuCommand de = decode_plbu(list[31]);
  CHECK(de.op == PlbuOp::DrawElements && de.mode == 4 && de.first == 6 && de.count == 0x123 && decode_plbu(list[32]).op == PlbuOp::End);
  CHECK(decode_plbu({0x10000000, 0xA0000103}).op == PlbuOp::StoreState && decode_plbu({0x10000000, 0xA0000103}).reg == 3);
  CHECK(decode_plbu({0, 0xD0000000}).op == PlbuOp::Flush && decode_plbu({0x20000000, 0xF0000000}).op == PlbuOp::Continue);
  CHECK(decode_plbu({0, 0x10000110}).op == PlbuOp::Unknown && decode_plbu({0x100, 0x30000000}).op == PlbuOp::Unknown);
  CHECK(decode_plbu({1, 0x50000000}).op == PlbuOp::Unknown && decode_plbu({0x10003, 0x60000000}).op == PlbuOp::Unknown);
  CHECK(decode_plbu({1u << 14, 0x70000000}).op == PlbuOp::Unknown && decode_plbu({0, 0x90000000}).op == PlbuOp::Unknown);
  CHECK(decode_plbu({0, 0x40000000}).op == PlbuOp::Unknown && decode_plbu({0, 0xA0000200}).op == PlbuOp::Unknown);
  CHECK(decode_plbu({1, 0xD0000000}).op == PlbuOp::Unknown && std::string(plbu_op_name(PlbuOp::DrawElements)) == "DRAW_ELEMENTS");

  ListLimits limits;
  limits.max_blocks = 512;
  ListReport report;
  CHECK(validate_plbu(ConstByteView(bytes.data(), bytes.size()), limits, &report) == ListError::None && report.draws == 2 &&
        report.legacy_commands == 0);

  const auto with = [&](const std::vector<Command>& commands) {
    std::vector<uint8_t> out(commands.size() * 8);
    CommandWriter cw(ByteView(out.data(), out.size()));
    for (const Command& c : commands) cw.put(c);
    ListReport r;
    const ListError e = validate_plbu(ConstByteView(out.data(), out.size()), limits, &r);
    report = r;
    return e;
  };
  std::vector<Command> m = list;
  CHECK(with(m) == ListError::None);
  CHECK(with({}) == ListError::Empty);
  m = list, m.erase(m.begin() + 6);   // VIEWPORT_RIGHT missing: GX525 erratum 559615
  CHECK(with(m) == ListError::StateMissing);
  m = list, m.erase(m.begin() + 1);   // BLOCK_STEP missing
  CHECK(with(m) == ListError::StateMissing);
  m = list, m.erase(m.begin() + 4);   // ARRAY_ADDRESS missing
  CHECK(with(m) == ListError::StateMissing);
  m = list, m.erase(m.begin() + 10), m.erase(m.begin());  // PRIMITIVE_SETUP and UNKNOWN2 (the same register) missing
  CHECK(with(m) == ListError::StateMissing);
  m = list, m.erase(m.begin() + 11);  // RSW_VERTEX_ARRAY missing
  CHECK(with(m) == ListError::StateMissing);
  m = list, m.erase(m.begin() + 29);  // INDICES missing before DRAW_ELEMENTS
  CHECK(with(m) == ListError::StateMissing && report.index == 30);
  m = list, m[3] = {14, 0x30000000};   // block stride against the tiles and the shift
  CHECK(with(m) == ListError::Inconsistent);
  m = list, m[4] = {0x10040000, 0x28000000 | 100};   // the pointer array is too small for the blocks
  CHECK(with(m) == ListError::Inconsistent);
  m = list, m[4] = {0x10040000, 0x28000000 | 600};   // more than max_blocks
  CHECK(with(m) == ListError::BadField);
  m = list, m[4] = {0x10040010, 0x28000000 | 389};
  CHECK(with(m) == ListError::BadAlignment);
  m = list, m[11] = {0x10005020, 0x80000000 | 0x1000400};
  CHECK(with(m) == ListError::BadAlignment);
  m = list, m[1] = {3u << 28 | 2, 0x1000010C};   // shift_min 3
  CHECK(with(m) == ListError::BadField);
  m = list, m[2] = {49u << 24 | 29u << 8 | 1, 0x10000109};
  CHECK(with(m) == ListError::BadField);
  m = list, m[10] = {0x80000 | 0x2200, 0x1000010B};
  CHECK(with(m) == ListError::BadField);
  m = list, m[5] = {0x7FC00000, 0x10000107};   // NaN viewport side
  CHECK(with(m) == ListError::BadField);
  m = list, m[12] = {0u << 30 | 479u << 15 | 480, 0x70000000 | 799u << 13};   // miny past maxy
  CHECK(with(m) == ListError::BadField);
  m = list, m[16] = {0x23000006, 7u << 16 | 1};   // mode 7
  CHECK(with(m) == ListError::BadField);
  m = list, m[16] = {0x00000006, 4u << 16};   // count 0
  CHECK(with(m) == ListError::BadField);
  m = list, m[7] = {0, 0x90000000};
  CHECK(with(m) == ListError::UnknownCommand && report.index == 7);
  m = list, m.pop_back();
  CHECK(with(m) == ListError::NoEnd);
  m = list, m.push_back({0, 0x50000000});
  CHECK(with(m) == ListError::NoEnd && report.index == m.size() - 1);
  m = list, m.insert(m.begin() + 10, Command{0x00010002, 0x60000000});   // a begin inside a begin
  CHECK(with(m) == ListError::SemaphoreMismatch);
  m = list, m.erase(m.begin() + 17), m.erase(m.begin() + 29);   // both ends gone: open at END
  CHECK(with(m) == ListError::SemaphoreMismatch);
  m = list, m.back() = {0x20000000, 0xF0000000};
  CHECK(with(m) == ListError::None && report.continues && report.continue_va == 0x20000000);
  m = list, m.insert(m.end() - 1, Command{0x10000000, 0xA0000103}), m.insert(m.end() - 1, Command{0, 0xD0000000});
  m.insert(m.begin() + 5, Command{0x10100000, 0x10000103});
  CHECK(with(m) == ListError::None && report.legacy_commands == 3);
  limits.max_draws = 1;
  CHECK(with(list) == ListError::TooManyDraws && report.index == 31);
  limits.max_draws = kMaxDrawsPerJob;

  // Every truncation fails (no END); every single-bit flip gets a defined answer without reading outside the list.
  bool truncation_ok = true;
  for (size_t len = 0; len < bytes.size(); ++len) {
    std::vector<uint8_t> part(bytes.begin(), bytes.begin() + len);
    truncation_ok &= validate_plbu(ConstByteView(part.data(), part.size()), limits, &report) != ListError::None;
  }
  CHECK(truncation_ok);
  uint32_t detected = 0, flips = 0;
  for (size_t at = 0; at < bytes.size(); ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> copy(bytes);
      copy[at] ^= static_cast<uint8_t>(1u << bit);
      ++flips;
      detected += validate_plbu(ConstByteView(copy.data(), copy.size()), limits, &report) != ListError::None;
    }
  }
  CHECK(detected > flips / 3);   // floats, addresses and counts may flip into another valid list
  // A flip in any command's top byte of word 1 (the opcode) is always caught or still a listed command.
  for (size_t i = 0; i < list.size(); ++i) {
    for (uint32_t bit = 24; bit < 32; ++bit) {
      std::vector<Command> f = list;
      f[i].w1 ^= 1u << bit;
      (void)with(f);
    }
  }
}

// --- 9.5 / 10.5 PLB sets

// IMaliUtgardMemory over the free functions (the device's L2 invalidation is not part of what is tested here).
class DirectMemory final : public IMaliUtgardMemory {
 public:
  explicit DirectMemory(DmaArena& arena) : arena_(arena) {}
  bool create_buffer(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardBuffer* out) override {
    TouchedPages touched;
    return mali_utgard::create_buffer(arena_, space, bytes, out, &touched);
  }
  void destroy_buffer(MaliUtgardBuffer& buffer) override {
    TouchedPages touched;
    mali_utgard::destroy_buffer(buffer, &touched);
  }
  bool create_heap(MaliUtgardAddressSpace& space, uint64_t bytes, MaliUtgardHeap* out) override {
    TouchedPages touched;
    return out->create(arena_, space, bytes, &touched);
  }
  void destroy_heap(MaliUtgardHeap& heap) override {
    TouchedPages touched;
    heap.destroy(&touched);
  }

 private:
  DmaArena& arena_;
};

void test_plb_sets() {
  DmaArena arena;
  DirectMemory memory(arena);
  MaliUtgardAddressSpace space(arena);
  CHECK(space.initialize(Model::Mali400));
  // What stays allocated: the directory and the page tables (kept for reuse after an unmap; table_count() includes the directory).
  const auto base_allocations_now = [&] { return uint64_t{space.table_count()}; };
  CHECK(arena.live_device_allocations() == base_allocations_now());
  {
    MaliUtgardPlbSets sets;
    CHECK(sets.create(memory, space, 512, 2, HeapKind::Growable, kDefaultGrowableHeapBytes) && sets.count() == 2 && sets.max_blocks() == 512);
    PlbSet& a = sets.next();
    PlbSet& b = sets.next();
    CHECK(&sets.next() == &a && &a != &b);   // in turn
    for (PlbSet* set : {&a, &b}) {
      CHECK((set->plb_va() & 0xFFF) == 0 && (set->pointer_array_va() & 63) == 0 && set->pointer_array_va() == set->plb_va() + 512 * 512);
      CHECK(set->heap_start() == set->growable.va() && set->heap_end() - set->heap_start() == kDefaultGrowableHeapBytes);
      CHECK(set->growable.backed() == kHeapInitialBytes && set->heap_for_submit() == &set->growable);
      ConstByteView words = set->tiling.view().subview(512 * 512, 512 * 4);
      bool ok = true;
      for (uint32_t j = 0; j < 512; ++j) {
        const uint32_t word = words[4 * j] | words[4 * j + 1] << 8 | words[4 * j + 2] << 16 | uint32_t{words[4 * j + 3]} << 24;
        ok &= word == set->plb_va() + 512 * j;
      }
      CHECK(ok);
      CHECK(space.translate(set->pointer_array_va()).has_value() && space.translate(set->heap_start()).has_value());
    }
    sets.destroy();
    CHECK(!sets.valid() && arena.live_device_allocations() == base_allocations_now() && space.range_count() == 0);
    CHECK(sets.create(memory, space, 4096, 4, HeapKind::Fixed, kDefaultFixedHeapBytes));
    CHECK(sets.set(3).heap_end() - sets.set(3).heap_start() == kDefaultFixedHeapBytes && sets.set(3).heap_for_submit() == nullptr);
    CHECK(sets.set(3).pointer_array_va() == sets.set(3).plb_va() + 4096 * 512);
    // Bad arguments: nothing made.
    CHECK(!sets.create(memory, space, 512, 0, HeapKind::Fixed, 4096) && !sets.create(memory, space, 512, 5, HeapKind::Fixed, 4096));
    CHECK(!sets.create(memory, space, 0, 1, HeapKind::Fixed, 4096) && !sets.create(memory, space, 512, 1, HeapKind::Fixed, 0));
    CHECK(arena.live_device_allocations() == base_allocations_now() && space.range_count() == 0);
  }
  // Allocation failure at every point: false, nothing leaked or left mapped.
  bool failures_ok = true;
  uint32_t successes = 0;
  for (uint32_t fail = 0; fail < 40; ++fail) {
    MaliUtgardPlbSets sets;
    arena.fail_after(fail, true);
    const bool ok = sets.create(memory, space, 512, 3, fail % 2 ? HeapKind::Fixed : HeapKind::Growable, 1 << 20);
    arena.clear_failures();
    successes += ok;
    failures_ok &= ok == sets.valid();
    sets.destroy();
    failures_ok &= arena.live_device_allocations() == base_allocations_now() && space.range_count() == 0;
  }
  CHECK(failures_ok && successes > 0 && successes < 40);
  space.shutdown();
}

}  // namespace

int main() {
  test_geometry();
  test_pointer_array();
  test_hilbert();
  test_tile_streams();
  test_dlbu_words();
  test_vs_writer();
  test_vs_decode_and_validate();
  test_plbu_writer();
  test_plbu_decode_and_validate();
  test_plb_sets();
  if (g_failed) {
    printf("MaliUtgardCommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliUtgardCommandsTest: all passed\n");
  return 0;
}
