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

// Host test of the GFX9 metadata (docs/Hardware/AMD/Vega.md 11.7, Vega.SwizzleEquations.md section 4). Beyond the values of 11.7
// (pipe bits, display DCC, constant encode, CMASK slice groups, modifiers) it checks the equations against the data layout of 11.6:
// every 256-byte block of colour data must have exactly one DCC key (constant over the block, different from every other block's,
// inside the metadata surface), every 8 x 8 depth tile one 4-byte HTILE word, and every 8 x 8 tile one CMASK nibble, for every
// configuration, element size, sample count and alignment.
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Metadata.hpp"

using namespace hardware::amd_gfx9;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr MetaConfig kConfigs[] = {MetaConfig::kGc9_0_1, MetaConfig::kGc9_2_1, MetaConfig::kGc9_4_0,
                                   MetaConfig::kGc9_1_0, MetaConfig::kGc9_2_2, MetaConfig::kGc9_3_0};
const char* config_name(MetaConfig c) {
  static const char* const names[] = {"9.0.1", "9.2.1", "9.4.0", "9.1.0", "9.2.2", "9.3.0"};
  return names[static_cast<uint32_t>(c)];
}
AddrConfig addr_of(MetaConfig c) { return addr_config(kMetaConfigGbAddrConfig[static_cast<uint32_t>(c)]); }

uint64_t g_rng = 0x2545F4914F6CDD1Dull;
uint32_t rnd(uint32_t limit) {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return static_cast<uint32_t>(g_rng % limit);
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
  in.with_metadata = true;
  return in;
}

SurfaceLayout layout_of(MetaConfig c, const SurfaceInput& in) {
  SurfaceLayout l;
  CHECK(compute_layout(addr_of(c), in, &l) == SurfaceStatus::kOk);
  return l;
}

void test_configs() {
  CHECK(meta_config(Chip::kVega10, 0x2A114042).value_or(MetaConfig::kGc9_3_0) == MetaConfig::kGc9_0_1);
  CHECK(meta_config(Chip::kPicasso, 0x24000042).value_or(MetaConfig::kGc9_3_0) == MetaConfig::kGc9_1_0);
  CHECK(meta_config(Chip::kGreenSardine, 0x26010042).value_or(MetaConfig::kGc9_0_1) == MetaConfig::kGc9_3_0);
  // Vega 20 and Renoir take SE / RB from the register (5.3): a full board matches, a harvested one has no equations.
  CHECK(meta_config(Chip::kVega20, gb_addr_config(Chip::kVega20, 0x08100000)).has_value());
  CHECK(!meta_config(Chip::kVega20, gb_addr_config(Chip::kVega20, 0x04100000)).has_value());
  CHECK(meta_config(Chip::kRenoir, gb_addr_config(Chip::kRenoir, 0x04000000)).has_value());
  CHECK(!meta_config(Chip::kRenoir, gb_addr_config(Chip::kRenoir, 0x00000000)).has_value());
  CHECK(!meta_config(Chip::kArcturus, 0x2A114042).has_value());
  CHECK(!meta_config(Chip::kAldebaran, 0x2A114042).has_value());
  CHECK(!meta_config(Chip::kVega12, 0x2A114042).has_value());

  // P of every table against the rule of 11.7.
  for (const MetaEquation& eq : kMetaEquations) {
    const AddrConfig c = addr_of(eq.config);
    const SwizzleMode mode = eq.kind == MetaKind::kHtile ? SwizzleMode::k64KB_Z_X : SwizzleMode::k64KB_S_X;
    CHECK_EQ(eq.pipe_bits, metadata_pipe_bits(c, mode, eq.aligned));
    CHECK(eq.bits >= 2 && ((kMetaTerms[eq.first + eq.bits - 1] >> 5) & 7) == 5);
  }
  CHECK_EQ(metadata_pipe_bits(addr_of(MetaConfig::kGc9_0_1), SwizzleMode::k4KB_S_X, true), 4);
  CHECK_EQ(metadata_pipe_bits(addr_of(MetaConfig::kGc9_0_1), SwizzleMode::k64KB_S_X, false), 0);
  AddrConfig wide;
  wide.log2_pipes = 3;
  wide.log2_shader_engines = 3;
  CHECK_EQ(metadata_pipe_bits(wide, SwizzleMode::k64KB_S_X, true), 5);    // capped at 5
  CHECK_EQ(metadata_pipe_bits(wide, SwizzleMode::k4KB_S_X, true), 4);     // capped at 12 - 8
}

// Per-block key checks: `block_of` names the data block an element belongs to; every block must have one key (unit = nibbles).
struct KeyCheck {
  std::unordered_map<uint64_t, uint64_t> key_of_block;
  std::unordered_map<uint64_t, uint64_t> block_of_key;
  bool ok = true;
  void add(uint64_t block, uint64_t key, const char* what) {
    if (!ok) return;
    auto a = key_of_block.find(block);
    if (a != key_of_block.end() && a->second != key) {
      printf("FAILED %s: block 0x%llx has keys 0x%llx and 0x%llx\n", what, (unsigned long long)block, (unsigned long long)a->second,
             (unsigned long long)key);
      ++g_failed;
      ok = false;
      return;
    }
    auto b = block_of_key.find(key);
    if (b != block_of_key.end() && b->second != block) {
      printf("FAILED %s: key 0x%llx shared by blocks 0x%llx and 0x%llx\n", what, (unsigned long long)key, (unsigned long long)b->second,
             (unsigned long long)block);
      ++g_failed;
      ok = false;
      return;
    }
    key_of_block[block] = key;
    block_of_key[key] = block;
  }
};

bool key_of(const MetaSurface& meta, const SurfaceLayout& l, ElementCoord e, uint32_t pbx, MetaAddress* a, const char* what) {
  const MetaStatus st = meta_address(meta, l, e, pbx, a);
  if (st != MetaStatus::kOk) {
    printf("FAILED %s: meta_address (%u,%u,%u) s%u m%u status %u\n", what, e.x, e.y, e.z, e.sample, e.mip, unsigned(st));
    ++g_failed;
    return false;
  }
  return true;
}

bool refused(MetaConfig c, bool aligned) { return c == MetaConfig::kGc9_2_1 && aligned; }   // gap G-V12META

void check_dcc(MetaConfig c, const SurfaceInput& in, bool aligned) {
  char what[128];
  snprintf(what, sizeof what, "DCC GC %s mode %u %uB %u samples %s %u mips %s", config_name(c), unsigned(in.mode), 1u << in.log2_bpe,
           1u << in.log2_samples, aligned ? "aligned" : "unaligned", in.mip_levels, in.volume ? "3D" : "2D");
  const SurfaceLayout l = layout_of(c, in);
  MetaSurface meta;
  const MetaKind kind = l.thick ? MetaKind::kDcc3d : MetaKind::kDcc2d;
  if (refused(c, aligned)) {
    CHECK(compute_meta_surface(c, kind, l, aligned, &meta) == MetaStatus::kNoEquation);
    return;
  }
  if (compute_meta_surface(c, kind, l, aligned, &meta) != MetaStatus::kOk) {
    printf("FAILED %s: no metadata surface\n", what);
    ++g_failed;
    return;
  }
  // The data block of 256 bytes: the 2D micro block, or the 3D 256-byte block of the kind.
  const SwizzleModeInfo info = swizzle_mode_info(static_cast<uint32_t>(in.mode));
  const BlockDim micro = l.thick ? *block_256b_3d(info.kind, in.log2_bpe) : *micro_block_2d(in.log2_bpe);
  KeyCheck keys;
  const uint32_t pbx = pipe_bank_xor(addr_of(c), in.mode, in.log2_bpe, 3);
  for (uint32_t m = 0; m < in.mip_levels && keys.ok; ++m) {
    const MipInfo& mip = l.mips[m];
    if (mip.in_tail) break;
    const uint32_t zs = in.volume ? mip.depth : in.depth;
    for (uint32_t z = 0; z < zs && keys.ok; z += (l.thick ? 1 : 1)) {
      for (uint32_t y = 0; y < mip.height && keys.ok; y += micro.height) {
        for (uint32_t x = 0; x < mip.width && keys.ok; x += micro.width) {
          for (uint32_t s = 0; s < (1u << in.log2_samples) && keys.ok; ++s) {
            // Two elements of the block: its corner and a random one inside it (both inside the mip).
            for (uint32_t k = 0; k < 2; ++k) {
              ElementCoord e{x, y, z, s, m};
              if (k == 1) {
                e.x = x + rnd(micro.width);
                e.y = y + rnd(micro.height);
                if (l.thick) e.z = z - z % micro.depth + rnd(micro.depth);
                if (e.x >= mip.width || e.y >= mip.height || e.z >= zs) continue;
              }
              MetaAddress a;
              if (!key_of(meta, l, e, pbx, &a, what)) {
                keys.ok = false;
                break;
              }
              CHECK(!a.high_nibble);
              const uint64_t zblock = l.thick ? e.z / micro.depth : e.z;
              const uint64_t block = ((((uint64_t{m} << 8 | s) << 16 | zblock) << 16 | (e.y / micro.height)) << 16) | (e.x / micro.width);
              keys.add(block, a.byte, what);
            }
          }
        }
      }
    }
  }
}

void test_dcc() {
  for (MetaConfig c : kConfigs) {
    for (uint8_t b = 0; b < 5; ++b) {
      for (uint8_t s : {0, 1, 3}) {
        for (bool aligned : {false, true}) {
          check_dcc(c, surface(SwizzleMode::k64KB_S_X, b, 768, 512, 2, 1, false, s), aligned);
        }
      }
      check_dcc(c, surface(SwizzleMode::k64KB_D_X, b, 1024, 600, 1, 1, false, 2), true);
      if (b < 4) check_dcc(c, surface(SwizzleMode::k64KB_R_X, b, 300, 1024, 1, 1), false);   // no R micro block for 16 bytes
      // With mips: the mips outside the tail, in mip-chain coordinates.
      check_dcc(c, surface(SwizzleMode::k64KB_S_X, b, 1024, 1024, 1, 6), true);
      check_dcc(c, surface(SwizzleMode::k64KB_S_X, b, 1024, 1024, 1, 6), false);
      // Thick.
      check_dcc(c, surface(SwizzleMode::k64KB_S_X, b, 128, 64, 64, 1, true), true);
      check_dcc(c, surface(SwizzleMode::k64KB_Z_X, b, 128, 64, 64, 1, true), false);
    }
  }
}

void test_htile_and_cmask() {
  for (MetaConfig c : kConfigs) {
    for (uint8_t b : {1, 2}) {
      for (uint8_t s : {0, 2}) {
        for (bool aligned : {false, true}) {
          for (uint8_t mips : {1, 5}) {
            const SurfaceLayout l = layout_of(c, surface(SwizzleMode::k64KB_Z_X, b, 1200, 800, 2, mips, false, s));
            MetaSurface meta;
            if (refused(c, aligned)) {
              CHECK(compute_meta_surface(c, MetaKind::kHtile, l, aligned, &meta) == MetaStatus::kNoEquation);
              continue;
            }
            CHECK(compute_meta_surface(c, MetaKind::kHtile, l, aligned, &meta) == MetaStatus::kOk);
            KeyCheck keys;
            for (uint32_t m = 0; m < mips && keys.ok; ++m) {
              if (l.mips[m].in_tail) break;
              for (uint32_t z = 0; z < 2; ++z) {
                for (uint32_t y = 0; y < l.mips[m].height; y += 8) {
                  for (uint32_t x = 0; x < l.mips[m].width && keys.ok; x += 8) {
                    MetaAddress a;
                    const ElementCoord e{x + rnd(8) % (l.mips[m].width - x < 8 ? l.mips[m].width - x : 8), y, z, 0, m};
                    char what[96];
                    snprintf(what, sizeof what, "HTILE GC %s %uB %u samples %s %u mips", config_name(c), 1u << b, 1u << s,
                             aligned ? "aligned" : "unaligned", mips);
                    if (!key_of(meta, l, e, 0x30, &a, what)) {
                      keys.ok = false;
                      break;
                    }
                    CHECK((a.byte & 3) == 0 && !a.high_nibble);
                    keys.add((uint64_t{m} << 40) | (uint64_t{z} << 32) | (uint64_t{y / 8} << 16) | (x / 8), a.byte, what);
                  }
                }
              }
            }
          }
        }
      }
    }
    for (bool aligned : {false, true}) {
      for (SwizzleMode mode : {SwizzleMode::k64KB_S_X, SwizzleMode::k64KB_Z_X, SwizzleMode::k64KB_R_X}) {
        const SurfaceLayout l = layout_of(c, surface(mode, 2, 1500, 1100, 3));
        MetaSurface meta;
        if (refused(c, aligned)) {
          CHECK(compute_meta_surface(c, MetaKind::kCmask, l, aligned, &meta) == MetaStatus::kNoEquation);
          continue;
        }
        CHECK(compute_meta_surface(c, MetaKind::kCmask, l, aligned, &meta) == MetaStatus::kOk);
        KeyCheck keys;
        for (uint32_t z = 0; z < 3 && keys.ok; ++z) {
          for (uint32_t y = 0; y < 1100 && keys.ok; y += 8) {
            for (uint32_t x = 0; x < 1500; x += 8) {
              MetaAddress a;
              char what[96];
              snprintf(what, sizeof what, "CMASK GC %s mode %u %s", config_name(c), unsigned(mode), aligned ? "aligned" : "unaligned");
              if (!key_of(meta, l, {x, y, z, 0, 0}, 0, &a, what)) {
                keys.ok = false;
                break;
              }
              keys.add((uint64_t{z} << 32) | (uint64_t{y / 8} << 16) | (x / 8), a.byte * 2 + a.high_nibble, what);
            }
          }
        }
      }
    }
  }
}

// The reason for gap G-V12META, kept as a test: when the companion is corrected this fails, and the refusal can be lifted.
void test_vega12_aligned_alias() {
  const MetaEquation* row = nullptr;
  for (const MetaEquation& eq : kMetaEquations) {
    if (eq.config == MetaConfig::kGc9_2_1 && eq.kind == MetaKind::kDcc2d && eq.log2_bpe == 2 && eq.log2_samples == 0 && eq.aligned &&
        !eq.mips) {
      row = &eq;
    }
  }
  CHECK(row != nullptr);
  if (row != nullptr) {
    // The 8 x 8 blocks at (16, 0) and (0, 16) of one metadata block.
    CHECK_EQ(meta_nibble_address(*row, 16, 0, 0, 0, 0), meta_nibble_address(*row, 0, 16, 0, 0, 0));
  }
}

void test_sizes_and_failures() {
  const MetaConfig v10 = MetaConfig::kGc9_0_1;
  // One aligned 1-byte DCC block of 2048 x 2048: 16 KiB of keys, one per 256 bytes.
  SurfaceLayout l = layout_of(v10, surface(SwizzleMode::k64KB_S_X, 0, 2048, 2048));
  MetaSurface meta;
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, l, true, &meta) == MetaStatus::kOk);
  CHECK(meta.blocks == 1 && meta.equation->log2_block_width == 11);
  CHECK_EQ(meta.size_bytes, 2048ull * 2048 / 256);
  // Unaligned 4-byte DCC, 512 x 512 blocks: 4 KiB per block, 2 x 2 blocks for 1024 x 1024.
  l = layout_of(v10, surface(SwizzleMode::k64KB_D_X, 2, 1024, 1024));
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, l, false, &meta) == MetaStatus::kOk);
  CHECK(meta.blocks_per_row == 2 && meta.blocks_per_column == 2);
  CHECK_EQ(meta.size_bytes, 1024ull * 1024 * 4 / 256);
  // HTILE: 4 bytes per 8 x 8.
  l = layout_of(v10, surface(SwizzleMode::k64KB_Z_X, 2, 256, 256));
  CHECK(compute_meta_surface(v10, MetaKind::kHtile, l, false, &meta) == MetaStatus::kOk);
  CHECK_EQ(meta.size_bytes, 32ull * 32 * 4);
  // An aligned key group holds blocks interleaved: the 2-byte table of Vega 10 places m0 and m1 low (bits 7, 8) and m2 at the top.
  l = layout_of(v10, surface(SwizzleMode::k64KB_S_X, 1, 4096, 1024));
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, l, true, &meta) == MetaStatus::kOk);
  CHECK(meta.rest_shift == 2 && meta.blocks == 2);
  CHECK_EQ(meta.size_bytes, 4096ull * 1024 * 2 / 256 * 2);   // the group of four blocks is allocated whole

  // What has no equation.
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, layout_of(v10, surface(SwizzleMode::k64KB_S, 2, 64, 64)), true, &meta) ==
        MetaStatus::kNoEquation);
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, layout_of(v10, surface(SwizzleMode::k64KB_Z_X, 2, 64, 64)), true, &meta) ==
        MetaStatus::kNoEquation);
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, layout_of(v10, surface(SwizzleMode::k4KB_S_X, 2, 64, 64)), true, &meta) ==
        MetaStatus::kNoEquation);
  CHECK(compute_meta_surface(v10, MetaKind::kDcc3d, layout_of(v10, surface(SwizzleMode::k64KB_S_X, 2, 64, 64)), true, &meta) ==
        MetaStatus::kNoEquation);
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, layout_of(v10, surface(SwizzleMode::k64KB_S_X, 2, 64, 64, 64, 1, true)), true,
                             &meta) == MetaStatus::kNoEquation);
  CHECK(compute_meta_surface(v10, MetaKind::kHtile, layout_of(v10, surface(SwizzleMode::k64KB_Z_X, 0, 64, 64)), true, &meta) ==
        MetaStatus::kNoEquation);
  CHECK(compute_meta_surface(v10, MetaKind::kHtile, layout_of(v10, surface(SwizzleMode::k64KB_S_X, 2, 64, 64)), true, &meta) ==
        MetaStatus::kNoEquation);
  CHECK(compute_meta_surface(v10, MetaKind::kCmask, layout_of(v10, surface(SwizzleMode::k64KB_S_T, 2, 64, 64)), true, &meta) ==
        MetaStatus::kNoEquation);

  // Coordinates outside the surface, and a mip in the tail.
  l = layout_of(v10, surface(SwizzleMode::k64KB_S_X, 2, 1024, 1024, 2, 8));
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, l, true, &meta) == MetaStatus::kOk);
  MetaAddress a;
  CHECK(meta_address(meta, l, {1024, 0, 0, 0, 0}, 0, &a) == MetaStatus::kBadArgument);
  CHECK(meta_address(meta, l, {0, 0, 2, 0, 0}, 0, &a) == MetaStatus::kBadArgument);
  CHECK(meta_address(meta, l, {0, 0, 0, 1, 0}, 0, &a) == MetaStatus::kBadArgument);
  CHECK(meta_address(meta, l, {0, 0, 0, 0, 8}, 0, &a) == MetaStatus::kBadArgument);
  CHECK(meta_address(meta, l, {512, 0, 0, 0, 1}, 0, &a) == MetaStatus::kBadArgument);
  CHECK(l.mips[4].in_tail);
  CHECK(meta_address(meta, l, {0, 0, 0, 0, 4}, 0, &a) == MetaStatus::kUnsupported);
  CHECK(meta_address(meta, l, {0, 0, 0, 0, 3}, 0, &a) == MetaStatus::kOk);
  MetaSurface empty;
  CHECK(meta_address(empty, l, {0, 0, 0, 0, 0}, 0, &a) == MetaStatus::kBadArgument);

  // The pipe-bank XOR of the data surface enters at bit 8, masked to P bits.
  l = layout_of(v10, surface(SwizzleMode::k64KB_S_X, 2, 1024, 1024));
  CHECK(compute_meta_surface(v10, MetaKind::kDcc2d, l, true, &meta) == MetaStatus::kOk);
  MetaAddress plain, swizzled;
  CHECK(meta_address(meta, l, {100, 200, 0, 0, 0}, 0, &plain) == MetaStatus::kOk);
  CHECK(meta_address(meta, l, {100, 200, 0, 0, 0}, 0xF5, &swizzled) == MetaStatus::kOk);
  CHECK_EQ(plain.byte ^ swizzled.byte, 0x5u << 8);
}

void test_display_and_cmask_groups() {
  CHECK(display_dcc(Chip::kVega10, 1, 64, 2) == DisplayDcc::kNone);
  CHECK(display_dcc(Chip::kRaven, 1, 11, 2) == DisplayDcc::kDirect);
  CHECK(display_dcc(Chip::kRaven2, 2, 3, 2) == DisplayDcc::kNone);
  CHECK(display_dcc(Chip::kRaven2, 2, 5, 2) == DisplayDcc::kRetile);
  CHECK(display_dcc(Chip::kRenoir, 2, 8, 2) == DisplayDcc::kRetile);
  CHECK(display_dcc(Chip::kRenoir, 2, 8, 3) == DisplayDcc::kNone);
  CHECK(display_dcc(Chip::kArcturus, 1, 120, 2) == DisplayDcc::kNone);

  CHECK(!dcc_constant_encode(Chip::kRaven, 0));
  CHECK(!dcc_constant_encode(Chip::kPicasso, 1));
  CHECK(dcc_constant_encode(Chip::kRaven2, 8));
  CHECK(dcc_constant_encode(Chip::kRenoir, 0));
  CHECK(dcc_constant_encode(Chip::kGreenSardine, 0));
  CHECK(!dcc_constant_encode(Chip::kVega20, 0));

  CHECK_EQ(cmask_slice_group(Chip::kVega10, 1024, 1024, 3), 8);
  CHECK_EQ(cmask_slice_group(Chip::kVega10, 1920, 1080, 3), 2);
  CHECK_EQ(cmask_slice_group(Chip::kVega20, 3000, 1000, 3), 8);   // c = 3: gcd 1
  CHECK_EQ(cmask_slice_group(Chip::kVega10, 4096, 4096, 3), 1);
  CHECK_EQ(cmask_slice_group(Chip::kVega10, 1024, 1024, 2), 1);
  CHECK_EQ(cmask_slice_group(Chip::kVega12, 1024, 512, 0), 2);
  CHECK_EQ(cmask_slice_group(Chip::kVega12, 1024, 512, 3), 4);
  CHECK_EQ(cmask_slice_group(Chip::kVega12, 2048, 1024, 3), 1);
  CHECK_EQ(cmask_slice_group(Chip::kVega12, 2048, 512, 1), 1);
  CHECK_EQ(cmask_slice_group(Chip::kRaven, 1024, 1024, 3), 1);
  CHECK_EQ(cmask_slice_group(Chip::kVega10, 0, 1024, 3), 1);
}

void test_modifiers() {
  const AddrConfig v10 = addr_config(0x2A114042);
  DccChoice dcc;
  dcc.enabled = true;
  dcc.pipe_aligned = true;
  const AmdModifier m = gfx9_modifier(v10, SwizzleMode::k64KB_S_X, dcc);
  const uint64_t expected = (uint64_t{2} << 56) | 1 | (25u << 8) | (1u << 13) | (1u << 15) | (1u << 16) | (4u << 21) | (4u << 24) |
                            (uint64_t{4} << 30) | (uint64_t{2} << 33);
  CHECK_EQ(encode_modifier(m), expected);
  const Optional<AmdModifier> back = decode_modifier(expected);
  CHECK(back.has_value());
  if (back.has_value()) {
    CHECK(back->tile == 25 && back->dcc && back->dcc_pipe_align && back->dcc_independent_64b && !back->dcc_retile);
    CHECK(back->pipe_xor_bits == 4 && back->bank_xor_bits == 4 && back->rb == 4 && back->pipe == 2 && back->tile_version == 1);
    CHECK_EQ(encode_modifier(*back), expected);
  }
  // Without DCC: no PIPE / RB; a non-XOR mode has no XOR bits; Raven2 4 KiB D_X: 1 pipe bit, 3 bank bits.
  const AmdModifier plain = gfx9_modifier(v10, SwizzleMode::k64KB_D, DccChoice{});
  CHECK_EQ(encode_modifier(plain), (uint64_t{2} << 56) | 1 | (10u << 8));
  const AmdModifier r2 = gfx9_modifier(addr_config(0x26013041), SwizzleMode::k4KB_D_X, DccChoice{});
  CHECK(r2.pipe_xor_bits == 1 && r2.bank_xor_bits == 3 && !r2.dcc && r2.rb == 0);
  DccChoice retile;
  retile.enabled = true;
  retile.retile = true;
  retile.constant_encode = true;
  const AmdModifier rt = gfx9_modifier(addr_config(0x26013041), SwizzleMode::k64KB_S_X, retile);
  CHECK(rt.dcc_retile && rt.dcc_constant_encode && !rt.dcc_pipe_align && rt.rb == 1 && rt.pipe == 1);
  // Every field round-trips.
  for (uint32_t k = 0; k < 2000; ++k) {
    AmdModifier r;
    r.tile_version = static_cast<uint8_t>(rnd(256));
    r.tile = static_cast<uint8_t>(rnd(32));
    r.dcc = rnd(2);
    r.dcc_retile = rnd(2);
    r.dcc_pipe_align = rnd(2);
    r.dcc_independent_64b = rnd(2);
    r.dcc_independent_128b = rnd(2);
    r.dcc_max_compressed_block = static_cast<uint8_t>(rnd(3));
    r.dcc_constant_encode = rnd(2);
    r.pipe_xor_bits = static_cast<uint8_t>(rnd(8));
    r.bank_xor_bits = static_cast<uint8_t>(rnd(8));
    r.packers = static_cast<uint8_t>(rnd(8));
    r.rb = static_cast<uint8_t>(rnd(8));
    r.pipe = static_cast<uint8_t>(rnd(8));
    const uint64_t v = encode_modifier(r);
    const Optional<AmdModifier> d = decode_modifier(v);
    CHECK(d.has_value() && encode_modifier(*d) == v);
  }
  CHECK(!decode_modifier(expected ^ (uint64_t{1} << 56)).has_value());   // another vendor
  CHECK(!decode_modifier(expected | (uint64_t{1} << 40)).has_value());   // a bit outside the fields
  CHECK(!decode_modifier(expected | (uint64_t{3} << 18)).has_value());   // undefined maximum block size
  CHECK(!decode_modifier(0).has_value());
}

}  // namespace

int main() {
  test_configs();
  test_dcc();
  test_htile_and_cmask();
  test_vega12_aligned_alias();
  test_sizes_and_failures();
  test_display_and_cmask_groups();
  test_modifiers();
  if (g_failed) {
    printf("AmdGfx9MetadataTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9MetadataTest: all passed\n");
  return 0;
}
