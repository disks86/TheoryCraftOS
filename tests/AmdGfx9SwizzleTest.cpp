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

// Host test of the GFX9 surface addressing (docs/Hardware/AMD/Vega.md 11.3-11.6). The address rules of 11.6 are checked against
// every data equation of Vega.SwizzleEquations.md section 3 (476 equations, generated into tests/data/AmdGfx9 by
// generate_swizzle.py) on every configuration of section 2, at random coordinates and with a pipe-bank XOR; the layout rules of
// 11.4-11.5 against values worked out by hand from the document; and every mip chain tried is checked to place every element of
// every mip at a distinct address inside the surface (which catches overlapping mips or tail offsets).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Swizzle.hpp"

using namespace hardware::amd_gfx9;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

#include "data/AmdGfx9/AmdGfx9DataEquations.inc"

uint64_t g_rng = 0x9E3779B97F4A7C15ull;
uint32_t rnd(uint32_t limit) {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return static_cast<uint32_t>(g_rng % limit);
}

uint64_t eval_terms(uint32_t word, uint32_t x, uint32_t y, uint32_t z) {
  uint64_t v = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    const uint32_t term = (word >> (8 * t)) & 0xFF;
    if (term == 0) continue;
    const uint32_t kind = term >> 5, index = term & 31;
    switch (kind) {
      case 1: v ^= (x >> index) & 1; break;
      case 2: v ^= (y >> index) & 1; break;
      case 3: v ^= (z >> index) & 1; break;
      case 6: break;   // byte-in-element: the element's first byte
      default: printf("  bad term kind %u\n", kind); ++g_failed; break;
    }
  }
  return v;
}

uint64_t eval_data(const DataEquation& eq, uint32_t x, uint32_t y, uint32_t z) {
  uint64_t out = 0;
  for (uint32_t i = 0; i < eq.bits; ++i) out |= eval_terms(kDataTerms[eq.first + i], x, y, z) << i;
  return out;
}

SurfaceLayout layout_of(const AddrConfig& c, SurfaceInput in) {
  SurfaceLayout l;
  const SurfaceStatus st = compute_layout(c, in, &l);
  if (st != SurfaceStatus::kOk) {
    printf("  compute_layout mode %u bpe %u samples %u %ux%ux%u mips %u volume %d: status %u\n", unsigned(in.mode), in.log2_bpe,
           in.log2_samples, in.width, in.height, in.depth, in.mip_levels, in.volume, unsigned(st));
    ++g_failed;
  }
  return l;
}

uint64_t address_of(const AddrConfig& c, const SurfaceLayout& l, ElementCoord e, uint32_t pbx = 0) {
  uint64_t a = ~uint64_t{0};
  const SurfaceStatus st = element_address(c, l, e, pbx, &a);
  if (st != SurfaceStatus::kOk) {
    printf("  element_address (%u,%u,%u) s%u m%u: status %u\n", e.x, e.y, e.z, e.sample, e.mip, unsigned(st));
    ++g_failed;
  }
  return a;
}

void test_mode_info_and_bits() {
  for (uint32_t m = 0; m < 40; ++m) {
    const bool reserved = (m >= 12 && m <= 15) || (m >= 28 && m <= 31) || m > 32;
    CHECK(swizzle_mode_info(m).valid == !reserved);
  }
  CHECK(swizzle_mode_info(0).kind == SwizzleKind::kLinear);
  CHECK(swizzle_mode_info(32).kind == SwizzleKind::kLinear);
  CHECK(swizzle_mode_info(2).kind == SwizzleKind::kD && swizzle_mode_info(2).log2_block == 8 && !swizzle_mode_info(2).xor_mode);
  CHECK(swizzle_mode_info(16).prt && swizzle_mode_info(16).xor_mode && swizzle_mode_info(16).kind == SwizzleKind::kZ);
  CHECK(swizzle_mode_info(23).kind == SwizzleKind::kR && swizzle_mode_info(23).log2_block == 12 && !swizzle_mode_info(23).prt);
  CHECK(swizzle_mode_info(25).kind == SwizzleKind::kS && swizzle_mode_info(25).log2_block == 16);

  using namespace swizzle_bits;
  CHECK_EQ(morton2d(0b11, 0b00, 2), 0b1010);       // a in the odd bits
  CHECK_EQ(morton2d(0b00, 0b11, 2), 0b0101);
  CHECK_EQ(morton3d(1, 0, 0, 1), 4);
  CHECK_EQ(morton3d(0, 1, 0, 1), 2);
  CHECK_EQ(morton3d(0, 0, 1, 1), 1);
  CHECK_EQ(reverse(0b0001, 4), 0b1000);
  CHECK_EQ(reverse(0b0110, 3), 0b0011);
  CHECK_EQ(reverse(0xFF, 0), 0);
  CHECK_EQ(fold_xor_2d(0b1000'0001, 4), 0b0000);   // 0001 ^ reverse(1000) = 0001 ^ 0001
  CHECK_EQ(de_mort(0b0101'0101, 4), 0xF);
  CHECK_EQ(de_mort(0b1010'1010, 4), 0);
}

void test_configurations() {
  for (const EquationConfig& cfg : kEquationConfigs) {
    const AddrConfig c = addr_config(cfg.gb_addr_config);
    CHECK_EQ(1u << c.log2_pipes, cfg.pipes);
    CHECK_EQ(1u << c.log2_shader_engines, cfg.shader_engines);
    CHECK_EQ(1u << c.log2_rbs_per_se, cfg.rbs_per_se);
    CHECK_EQ(1u << c.log2_banks, cfg.banks);
    CHECK_EQ(1u << c.log2_max_compressed_frags, cfg.max_compressed_frags);
    CHECK_EQ(pipe_xor_bits(c, 12), cfg.pipe_xor_4k);
    CHECK_EQ(pipe_xor_bits(c, 16), cfg.pipe_xor_64k);
    CHECK_EQ(bank_xor_bits(c, 12), cfg.bank_xor_4k);
    CHECK_EQ(bank_xor_bits(c, 16), cfg.bank_xor_64k);
    CHECK_EQ(pipe_xor_bits(c, 8), 0);
    CHECK_EQ(bank_xor_bits(c, 8), 0);
  }
}

void test_block_dimensions() {
  const uint32_t w2[5] = {16, 16, 8, 8, 4}, h2[5] = {16, 8, 8, 4, 4};
  const uint32_t w3[5] = {16, 8, 8, 8, 4}, h3[5] = {8, 8, 8, 4, 4}, d3[5] = {8, 8, 4, 4, 4};
  for (uint32_t b = 0; b < 5; ++b) {
    const BlockDim m2 = *micro_block_2d(b), m3 = *micro_block_3d(b);
    CHECK(m2.width == w2[b] && m2.height == h2[b] && m2.depth == 1);
    CHECK(m3.width == w3[b] && m3.height == h3[b] && m3.depth == d3[b]);
    CHECK_EQ(uint64_t{m2.width} * m2.height << b, 256);
    CHECK_EQ(uint64_t{m3.width} * m3.height * m3.depth << b, 1024);
    for (SwizzleKind k : {SwizzleKind::kS, SwizzleKind::kZ}) {
      const BlockDim t = *block_256b_3d(k, b);
      CHECK_EQ(uint64_t{t.width} * t.height * t.depth << b, 256);
    }
  }
  CHECK(!micro_block_2d(5).has_value());
  CHECK(!block_256b_3d(SwizzleKind::kD, 0).has_value());
  BlockDim z = *block_256b_3d(SwizzleKind::kZ, 3);
  CHECK(z.width == 4 && z.height == 2 && z.depth == 4);
  BlockDim s = *block_256b_3d(SwizzleKind::kS, 1);
  CHECK(s.width == 8 && s.height == 4 && s.depth == 4);

  // Every macro block keeps its byte size whatever the samples (11.4).
  for (uint32_t mode = 1; mode < 28; ++mode) {
    const SwizzleModeInfo info = swizzle_mode_info(mode);
    if (!info.valid) continue;
    for (uint32_t b = 0; b < 5; ++b) {
      for (uint32_t samples = 0; samples < 4; ++samples) {
        const Optional<BlockDim> d = macro_block(static_cast<SwizzleMode>(mode), b, samples, false);
        CHECK(d.has_value());
        if (d.has_value()) {
          CHECK(d->width >= 1 && d->height >= 1 && d->depth == 1);
          CHECK_EQ((uint64_t{d->width} * d->height << b) << samples, uint64_t{1} << info.log2_block);
        }
      }
      const Optional<BlockDim> t = macro_block(static_cast<SwizzleMode>(mode), b, 0, true);
      const bool thick_ok = (info.kind == SwizzleKind::kS || info.kind == SwizzleKind::kZ) && info.log2_block >= 12;
      CHECK(t.has_value() == thick_ok);
      if (t.has_value()) CHECK_EQ(uint64_t{t->width} * t->height * t->depth << b, uint64_t{1} << info.log2_block);
    }
  }
  BlockDim d = *macro_block(SwizzleMode::k64KB_S, 2, 0, false);
  CHECK(d.width == 128 && d.height == 128);
  d = *macro_block(SwizzleMode::k4KB_Z, 0, 0, false);
  CHECK(d.width == 64 && d.height == 64);
  d = *macro_block(SwizzleMode::k64KB_Z_X, 2, 1, false);   // n even: width >>= q + r = 1
  CHECK(d.width == 64 && d.height == 128);
  d = *macro_block(SwizzleMode::k64KB_Z_X, 2, 3, false);   // q = 1, r = 1: width >>= 2, height >>= 1
  CHECK(d.width == 32 && d.height == 64);
  d = *macro_block(SwizzleMode::k4KB_S, 2, 0, true);        // a = 0, c = 2: 8 x 16 x 8
  CHECK(d.width == 8 && d.height == 16 && d.depth == 8);
  d = *macro_block(SwizzleMode::k64KB_S_X, 2, 0, true);     // a = 2, c = 0: 32 x 32 x 16
  CHECK(d.width == 32 && d.height == 32 && d.depth == 16);
  CHECK(!macro_block(SwizzleMode::k64KB_R, 2, 0, true).has_value());
  CHECK(!macro_block(SwizzleMode::k256B_S, 2, 0, true).has_value());
  CHECK(!macro_block(SwizzleMode::k64KB_S, 2, 1, true).has_value());
  CHECK(!macro_block(SwizzleMode::kLinear, 2, 0, false).has_value());
  CHECK(!macro_block(static_cast<SwizzleMode>(13), 2, 0, false).has_value());
}

// Every equation of section 3 against the rules of 11.6 (bits below the block size).
void test_against_equations() {
  uint32_t checked = 0;
  for (const DataEquation& eq : kDataEquations) {
    const SwizzleModeInfo info = swizzle_mode_info(eq.mode);
    for (uint32_t ci = 0; ci < 6; ++ci) {
      if (!(eq.config_mask & (1u << ci))) continue;
      const AddrConfig c = addr_config(kEquationConfigs[ci].gb_addr_config);
      SurfaceInput in;
      in.mode = static_cast<SwizzleMode>(eq.mode);
      in.log2_bpe = eq.log2_bpe;
      in.volume = eq.type != 0;
      in.width = 2048;
      in.height = 2048;
      in.depth = 256;
      const SurfaceLayout l = layout_of(c, in);
      CHECK(l.thick == (eq.type == 2));
      const uint32_t n = info.log2_block;
      CHECK_EQ(eq.bits, n);
      const uint32_t pipe_bits = info.xor_mode ? pipe_xor_bits(c, n) : 0;
      for (uint32_t k = 0; k < 48; ++k) {
        const uint32_t x = rnd(2048), y = rnd(2048), z = rnd(256);
        const uint64_t want = eval_data(eq, x, y, z);
        const uint64_t got = address_of(c, l, {x, y, z, 0, 0}) & ((uint64_t{1} << n) - 1);
        if (got != want) {
          printf("FAILED equation line %u (config %s): (%u,%u,%u) address 0x%llx, equation 0x%llx\n", eq.line,
                 kEquationConfigs[ci].gc, x, y, z, (unsigned long long)got, (unsigned long long)want);
          ++g_failed;
          break;
        }
        // The pipe-bank XOR goes on top from bit 8 (section 1 of the companion).
        if (info.xor_mode) {
          const uint32_t pbx = rnd(1u << (n - 8));
          const uint64_t with = address_of(c, l, {x, y, z, 0, 0}, pbx) & ((uint64_t{1} << n) - 1);
          const uint64_t expected = want ^ ((uint64_t{pbx & ((1u << pipe_bits) - 1)} << 8) | (uint64_t{pbx >> pipe_bits} << (8 + pipe_bits)));
          CHECK_EQ(with, expected & ((uint64_t{1} << n) - 1));
        }
        ++checked;
      }
    }
  }
  CHECK(checked > 476 * 48);
}

// Every element of every mip and slice lands at a distinct, element-aligned address inside the surface.
void check_bijective(const AddrConfig& c, const SurfaceInput& in, const char* what) {
  const SurfaceLayout l = layout_of(c, in);
  const uint64_t elements = l.total_bytes >> in.log2_bpe;
  std::vector<uint8_t> seen((elements + 7) / 8, 0);
  const uint32_t samples = 1u << in.log2_samples;
  uint64_t count = 0;
  bool ok = true;
  for (uint32_t m = 0; m < in.mip_levels && ok; ++m) {
    const MipInfo& mip = l.mips[m];
    const uint32_t zs = in.volume ? mip.depth : in.depth;
    for (uint32_t z = 0; z < zs && ok; ++z) {
      for (uint32_t y = 0; y < mip.height && ok; ++y) {
        for (uint32_t x = 0; x < mip.width && ok; ++x) {
          for (uint32_t s = 0; s < samples && ok; ++s) {
            const uint64_t a = address_of(c, l, {x, y, z, s, m}, 0x5A);
            if (a >= l.total_bytes || (a & ((1u << in.log2_bpe) - 1)) != 0) {
              printf("FAILED %s: mip %u (%u,%u,%u) s%u address 0x%llx outside 0x%llx\n", what, m, x, y, z, s, (unsigned long long)a,
                     (unsigned long long)l.total_bytes);
              ++g_failed;
              ok = false;
              break;
            }
            const uint64_t e = a >> in.log2_bpe;
            if (seen[e / 8] & (1u << (e % 8))) {
              printf("FAILED %s: mip %u (%u,%u,%u) s%u address 0x%llx used twice\n", what, m, x, y, z, s, (unsigned long long)a);
              ++g_failed;
              ok = false;
              break;
            }
            seen[e / 8] |= static_cast<uint8_t>(1u << (e % 8));
            ++count;
          }
        }
      }
    }
  }
  CHECK(count <= elements);
}

SurfaceInput surface(SwizzleMode mode, uint8_t b, uint32_t w, uint32_t h, uint32_t d = 1, uint8_t mips = 1, bool volume = false,
                     uint8_t samples = 0) {
  SurfaceInput in;
  in.mode = mode;
  in.log2_bpe = b;
  in.width = w;
  in.height = h;
  in.depth = d;
  in.mip_levels = mips;
  in.volume = volume;
  in.log2_samples = samples;
  return in;
}

void test_layout() {
  const AddrConfig vega10 = addr_config(0x2A114042);
  const AddrConfig raven2 = addr_config(0x26013041);

  // X-major chain: 1024 x 1024, 4 bytes, 64 KiB blocks of 128 x 128; 11 mips, mips 4.. in the tail at block (5, 10).
  SurfaceLayout l = layout_of(vega10, surface(SwizzleMode::k64KB_S_X, 2, 1024, 1024, 1, 11));
  CHECK(l.major == MipMajor::kX);
  CHECK_EQ(l.first_tail_mip, 4);
  CHECK(l.mips[1].x == 0 && l.mips[1].y == 8);
  CHECK(l.mips[2].x == 4 && l.mips[2].y == 8);
  CHECK(l.mips[3].x == 4 && l.mips[3].y == 10);
  for (uint32_t m = 4; m < 11; ++m) CHECK(l.mips[m].in_tail && l.mips[m].x == 5 && l.mips[m].y == 10);
  CHECK(!l.mips[3].in_tail);
  CHECK_EQ(l.mips[4].tail_offset, 2048u / 16 * 256);   // index 0 + 20 - 16 = 4: 128 x 256
  CHECK_EQ(l.mips[5].tail_offset, 64 * 256);
  CHECK_EQ(l.mips[10].tail_offset, 5 * 256);
  CHECK_EQ(l.chain_pitch, 1024);
  CHECK_EQ(l.chain_height, 1536);                       // 8 + RoundHalf(8) blocks
  CHECK_EQ(l.epitch, 1535);
  CHECK_EQ(l.total_bytes, 8ull * 12 * 65536);
  CHECK_EQ(l.base_alignment, 65536);
  check_bijective(vega10, surface(SwizzleMode::k64KB_S_X, 2, 1024, 1024, 1, 11), "64KB_S_X 1024x1024 11 mips");
  // The tail mip's address: block (5, 10) of an 8-block-wide chain, plus the tail offset.
  {
    const SurfaceLayout p = layout_of(vega10, surface(SwizzleMode::k64KB_S, 2, 1024, 1024, 1, 11));
    CHECK_EQ(address_of(vega10, p, {0, 0, 0, 0, 4}), (uint64_t{10 * 8 + 5} << 16) | 32768);
    CHECK_EQ(address_of(vega10, p, {0, 0, 0, 0, 1}), uint64_t{8 * 8} << 16);
    CHECK_EQ(address_of(vega10, p, {130, 260, 0, 0, 0}) >> 16, 2 * 8 + 1);
  }

  // Y-major chain: 256 x 1024, 3 mips; step 7 pads RoundHalf(2) = 1, plus 1 because 3 mips are outside the tail.
  l = layout_of(vega10, surface(SwizzleMode::k64KB_D, 2, 256, 1024, 1, 3));
  CHECK(l.major == MipMajor::kY);
  CHECK(l.mips[1].x == 2 && l.mips[1].y == 0);
  CHECK(l.mips[2].x == 2 && l.mips[2].y == 4);
  CHECK_EQ(l.first_tail_mip, 3);
  CHECK_EQ(l.chain_pitch, 4 * 128);
  CHECK_EQ(l.chain_height, 1024);
  CHECK_EQ(l.epitch, 511);
  check_bijective(vega10, surface(SwizzleMode::k64KB_D, 2, 256, 1024, 1, 3), "64KB_D 256x1024 3 mips");
  // Two mips: no extra block.
  l = layout_of(vega10, surface(SwizzleMode::k64KB_D, 2, 256, 1024, 1, 2));
  CHECK_EQ(l.chain_pitch, 3 * 128);

  // Mip 0 already in the tail: 32 x 32 with 6 mips; pitch and height become the tail (64 x 128).
  l = layout_of(vega10, surface(SwizzleMode::k64KB_S, 2, 32, 32, 1, 6));
  CHECK_EQ(l.first_tail_mip, 0);
  CHECK_EQ(l.chain_pitch, 64);
  CHECK_EQ(l.chain_height, 128);
  CHECK_EQ(l.epitch, 127);
  CHECK_EQ(l.mips[0].tail_offset, 32768);
  CHECK_EQ(l.mips[5].tail_offset, 6 * 256);
  CHECK_EQ(l.total_bytes, 65536);
  check_bijective(vega10, surface(SwizzleMode::k64KB_S, 2, 32, 32, 1, 6), "64KB_S 32x32 6 mips");
  // A single mip of the same size is not a tail.
  l = layout_of(vega10, surface(SwizzleMode::k64KB_S, 2, 32, 32));
  CHECK_EQ(l.first_tail_mip, 1);
  CHECK_EQ(l.chain_pitch, 128);
  CHECK_EQ(l.mips[0].tail_offset, 0);

  // Linear: 256-byte pitch, mips stacked.
  l = layout_of(vega10, surface(SwizzleMode::kLinear, 2, 100, 50, 1, 3));
  CHECK_EQ(l.pitch, 128);
  CHECK_EQ(l.chain_height, 50 + 25 + 12);
  CHECK_EQ(l.mips[2].linear_row, 75);
  CHECK_EQ(l.epitch, 86);
  CHECK_EQ(l.slice_bytes, 128ull * 87 * 4);
  CHECK_EQ(address_of(vega10, l, {3, 2, 0, 0, 1}), ((50ull + 2) * 128 + 3) * 4);
  l = layout_of(vega10, surface(SwizzleMode::kLinearGeneral, 2, 100, 50, 2));
  CHECK_EQ(l.pitch, 100);
  CHECK_EQ(l.epitch, 99);
  CHECK_EQ(address_of(vega10, l, {1, 1, 1, 0, 0}), 100ull * 50 * 4 + (100 + 1) * 4);
  check_bijective(vega10, surface(SwizzleMode::kLinear, 0, 300, 70, 3, 5), "linear 300x70x3 5 mips");

  // Display and rotated single-mip 2D surfaces are padded to 32 elements.
  CHECK_EQ(layout_of(vega10, surface(SwizzleMode::k256B_D, 2, 20, 8)).pitch, 32);
  CHECK_EQ(layout_of(vega10, surface(SwizzleMode::k256B_R, 2, 20, 8)).pitch, 32);
  CHECK_EQ(layout_of(vega10, surface(SwizzleMode::k256B_S, 2, 20, 8)).pitch, 24);
  CHECK_EQ(layout_of(vega10, surface(SwizzleMode::k256B_D, 2, 20, 8, 1, 1, false, 1)).pitch, 20);   // 2 samples: 4 x 8 block, no pad

  // Thick: 64 x 64 x 64 of 4 bytes in 32 x 32 x 16 blocks.
  l = layout_of(vega10, surface(SwizzleMode::k64KB_S_X, 2, 64, 64, 64, 1, true));
  CHECK(l.thick);
  CHECK(l.pitch_blocks == 2 && l.height_blocks == 2 && l.depth_blocks == 4);
  CHECK_EQ(l.total_bytes, 64ull * 64 * 64 * 4);
  check_bijective(vega10, surface(SwizzleMode::k64KB_S_X, 2, 64, 64, 64, 1, true), "64KB_S_X 64^3");
  check_bijective(vega10, surface(SwizzleMode::k4KB_Z_X, 1, 64, 48, 40, 6, true), "4KB_Z_X 64x48x40 6 mips");
  check_bijective(raven2, surface(SwizzleMode::k64KB_S, 3, 40, 40, 200, 8, true), "64KB_S thick 40x40x200 8 mips");
  // A 3D surface in a D mode is thin: slices stay unaligned.
  l = layout_of(vega10, surface(SwizzleMode::k64KB_D_X, 2, 64, 64, 5, 1, true));
  CHECK(!l.thick && l.depth_blocks == 5);

  // Mip chains, arrays and MSAA over the modes.
  check_bijective(vega10, surface(SwizzleMode::k64KB_Z_X, 2, 300, 200, 3, 9), "64KB_Z_X 300x200x3 9 mips");
  check_bijective(raven2, surface(SwizzleMode::k64KB_R_X, 0, 517, 129, 1, 10), "64KB_R_X 517x129 10 mips");
  check_bijective(vega10, surface(SwizzleMode::k4KB_D, 4, 130, 60, 2, 8), "4KB_D 16B 130x60x2 8 mips");
  check_bijective(vega10, surface(SwizzleMode::k64KB_S_T, 3, 256, 512, 1, 10), "64KB_S_T 256x512 10 mips");
  check_bijective(vega10, surface(SwizzleMode::k64KB_Z_X, 2, 100, 70, 2, 1, false, 2), "64KB_Z_X 4 samples");
  check_bijective(raven2, surface(SwizzleMode::k64KB_S_X, 1, 100, 70, 1, 1, false, 1), "64KB_S_X 2 samples");
  check_bijective(vega10, surface(SwizzleMode::k64KB_D, 0, 100, 70, 1, 1, false, 3), "64KB_D 8 samples");
  check_bijective(vega10, surface(SwizzleMode::k256B_S, 1, 33, 17, 4), "256B_S 33x17x4");

  // Base alignment (11.5 step 3).
  SurfaceInput meta = surface(SwizzleMode::k4KB_S, 2, 64, 64);
  CHECK_EQ(layout_of(vega10, meta).base_alignment, 256);
  meta.with_metadata = true;
  CHECK_EQ(layout_of(vega10, meta).base_alignment, 256u << 4);
  CHECK_EQ(layout_of(vega10, surface(SwizzleMode::k4KB_S_X, 2, 64, 64)).base_alignment, 4096);
  CHECK_EQ(layout_of(raven2, surface(SwizzleMode::k64KB_Z_T, 2, 64, 64)).base_alignment, 65536);
}

void test_failures() {
  const AddrConfig c = addr_config(0x2A114042);
  SurfaceLayout l;
  CHECK(compute_layout(c, surface(static_cast<SwizzleMode>(12), 2, 64, 64), &l) == SurfaceStatus::kBadMode);
  CHECK(compute_layout(c, surface(static_cast<SwizzleMode>(33), 2, 64, 64), &l) == SurfaceStatus::kBadMode);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 5, 64, 64), &l) == SurfaceStatus::kBadArgument);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, 0, 64), &l) == SurfaceStatus::kBadArgument);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, 64, 0), &l) == SurfaceStatus::kBadArgument);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, 64, 64, 0), &l) == SurfaceStatus::kBadArgument);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, kMaxDimension + 1, 64), &l) == SurfaceStatus::kBadArgument);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, 64, 64, 1, 8), &l) == SurfaceStatus::kBadArgument);   // 7 at most
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, 64, 64, 1, 0), &l) == SurfaceStatus::kBadArgument);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, 64, 64, 1, 1, false, 4), &l) == SurfaceStatus::kBadArgument);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_R, 4, 64, 64), &l) == SurfaceStatus::kUnsupported);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_R_X, 2, 64, 64, 4, 1, true), &l) == SurfaceStatus::kUnsupported);
  CHECK(compute_layout(c, surface(SwizzleMode::k256B_S, 2, 64, 64, 4, 1, true), &l) == SurfaceStatus::kUnsupported);
  CHECK(compute_layout(c, surface(SwizzleMode::k256B_S, 2, 64, 64, 1, 2), &l) == SurfaceStatus::kUnsupported);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, 64, 64, 4, 1, true, 1), &l) == SurfaceStatus::kUnsupported);
  CHECK(compute_layout(c, surface(SwizzleMode::kLinear, 2, 64, 64, 1, 1, false, 1), &l) == SurfaceStatus::kUnsupported);
  CHECK(compute_layout(c, surface(SwizzleMode::k64KB_S, 2, kMaxDimension, kMaxDimension, kMaxDimension, 15, true), &l) ==
        SurfaceStatus::kOk);
  CHECK(l.total_bytes >= (uint64_t{kMaxDimension} * kMaxDimension * kMaxDimension) << 2);   // over 16 TiB, without wrapping

  l = layout_of(c, surface(SwizzleMode::k64KB_S_X, 2, 100, 60, 3, 3));
  uint64_t a = 0;
  CHECK(element_address(c, l, {100, 0, 0, 0, 0}, 0, &a) == SurfaceStatus::kBadArgument);
  CHECK(element_address(c, l, {0, 60, 0, 0, 0}, 0, &a) == SurfaceStatus::kBadArgument);
  CHECK(element_address(c, l, {0, 0, 3, 0, 0}, 0, &a) == SurfaceStatus::kBadArgument);
  CHECK(element_address(c, l, {0, 0, 0, 1, 0}, 0, &a) == SurfaceStatus::kBadArgument);
  CHECK(element_address(c, l, {0, 0, 0, 0, 3}, 0, &a) == SurfaceStatus::kBadArgument);
  CHECK(element_address(c, l, {50, 0, 0, 0, 1}, 0, &a) == SurfaceStatus::kBadArgument);   // mip 1 is 50 wide
  CHECK(element_address(c, l, {49, 29, 2, 0, 1}, 0, &a) == SurfaceStatus::kOk);
  CHECK(element_address(c, l, {0, 0, 0, 0, 200}, 0, &a) == SurfaceStatus::kBadArgument);
}

void test_pipe_bank_xor() {
  const AddrConfig vega10 = addr_config(0x2A114042), vega12 = addr_config(0x24104041), raven = addr_config(0x24000042),
                   raven2 = addr_config(0x26013041);
  // Vega 10, 64 KiB: 4 pipe bits, 4 bank bits, the tables of 11.6.
  CHECK_EQ(pipe_bank_xor(vega10, SwizzleMode::k64KB_S_X, 2, 1), 7u << 4);
  CHECK_EQ(pipe_bank_xor(vega10, SwizzleMode::k64KB_S_X, 3, 1), 7u << 4);
  CHECK_EQ(pipe_bank_xor(vega10, SwizzleMode::k64KB_S_X, 2, 2), 4u << 4);
  CHECK_EQ(pipe_bank_xor(vega10, SwizzleMode::k64KB_S_X, 4, 2), 8u << 4);
  CHECK_EQ(pipe_bank_xor(vega10, SwizzleMode::k64KB_S_X, 2, 17), 7u << 4);   // index masked to 4 bits
  CHECK_EQ(pipe_bank_xor(vega10, SwizzleMode::k4KB_S_X, 2, 5), 0);           // no bank bits in 4 KiB on Vega 10
  CHECK_EQ(pipe_bank_xor(vega10, SwizzleMode::k64KB_S, 2, 5), 0);            // not an XOR mode
  // Vega 12, 4 KiB: 3 pipe bits, 1 bank bit: index x max(1, 0).
  CHECK_EQ(pipe_bank_xor(vega12, SwizzleMode::k4KB_D_X, 2, 1), 1u << 3);
  CHECK_EQ(pipe_bank_xor(vega12, SwizzleMode::k4KB_D_X, 2, 2), 0);
  // Raven2: 1 pipe bit, 3 bank bits: index x 3.
  CHECK_EQ(pipe_bank_xor(raven2, SwizzleMode::k64KB_R_X, 2, 1), 3u << 1);
  CHECK_EQ(pipe_bank_xor(raven2, SwizzleMode::k64KB_R_X, 2, 3), (9u & 7) << 1);
  CHECK_EQ(pipe_bank_xor(raven, SwizzleMode::k64KB_R_X, 2, 3), 0);
  // One slice of an array as its own surface (11.6 rule 4) addresses like the array's slice (11.6 step 4).
  CHECK_EQ(slice_pipe_bank_xor(vega10, SwizzleMode::k64KB_S_X, 0, 1), 8);
  CHECK_EQ(slice_pipe_bank_xor(vega10, SwizzleMode::k64KB_S_X, 0, 0x10), 0x80);
  CHECK_EQ(slice_pipe_bank_xor(vega10, SwizzleMode::k64KB_S, 0x70, 3), 0);
  for (const AddrConfig* c : {&vega10, &vega12, &raven, &raven2}) {
    for (SwizzleMode mode : {SwizzleMode::k64KB_S_X, SwizzleMode::k4KB_Z_X, SwizzleMode::k64KB_R_X}) {
      const SurfaceLayout array = layout_of(*c, surface(mode, 2, 256, 256, 64));
      const SurfaceLayout single = layout_of(*c, surface(mode, 2, 256, 256, 1));
      const uint32_t n = swizzle_mode_info(static_cast<uint32_t>(mode)).log2_block;
      const uint64_t mask = (uint64_t{1} << n) - 1;
      for (uint32_t k = 0; k < 64; ++k) {
        const uint32_t x = rnd(256), y = rnd(256), slice = rnd(64);
        const uint32_t pbx = pipe_bank_xor(*c, mode, 2, k);
        const uint64_t in_array = address_of(*c, array, {x, y, slice, 0, 0}, pbx) & mask;
        const uint64_t alone = address_of(*c, single, {x, y, 0, 0, 0}, slice_pipe_bank_xor(*c, mode, pbx, slice)) & mask;
        CHECK_EQ(in_array, alone);
      }
    }
  }
}

}  // namespace

int main() {
  test_mode_info_and_bits();
  test_configurations();
  test_block_dimensions();
  test_against_equations();
  test_layout();
  test_failures();
  test_pipe_bank_xor();
  if (g_failed) {
    printf("AmdGfx9SwizzleTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9SwizzleTest: all passed\n");
  return 0;
}
