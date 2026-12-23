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

// Host test of Navi3x.md 11.3 and Navi3x.Swizzle.md: the swizzle modes and where they are allowed, block extents, the generated
// equations (every equation a bijection over its block, spot values from the companion, the row formulas against the row labels),
// the pipe/bank XOR, element addresses with their failure paths, the DCC key and HTILE equations, the DCC control word, and the format
// modifiers (list, encode / decode, import rules, and a bit-flip pass over the decoder).
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSurface.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSwizzleTables.hpp"

using namespace hardware::amd_navi3x;
using namespace hardware::amd_navi3x::surface;
namespace tables = hardware::amd_navi3x::swizzle_tables;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr SwizzleMode kAllModes[] = {
    SwizzleMode::kLinear,    SwizzleMode::k256B_D,   SwizzleMode::k4KB_S,     SwizzleMode::k4KB_D,     SwizzleMode::k64KB_S,
    SwizzleMode::k64KB_D,    SwizzleMode::k64KB_S_T, SwizzleMode::k64KB_D_T,  SwizzleMode::k4KB_S_X,   SwizzleMode::k4KB_D_X,
    SwizzleMode::k64KB_Z_X,  SwizzleMode::k64KB_S_X, SwizzleMode::k64KB_D_X,  SwizzleMode::k64KB_R_X,  SwizzleMode::k256KB_Z_X,
    SwizzleMode::k256KB_S_X, SwizzleMode::k256KB_D_X, SwizzleMode::k256KB_R_X,
};

void test_modes() {
  uint32_t valid = 0;
  for (uint32_t v = 0; v < 40; ++v) {
    const Optional<SwizzleMode> m = swizzle_mode(v);
    valid += m.has_value() ? (1u << (v & 31)) * (v < 32) : 0;
  }
  // 0, 2, 5, 6, 9, 10, 17, 18, 21, 22, 24..31.
  CHECK(valid == 0xFF660665u);
  CHECK(block_log2(SwizzleMode::kLinear) == 0 && block_log2(SwizzleMode::k256B_D) == 8 && block_log2(SwizzleMode::k4KB_S_X) == 12 &&
        block_log2(SwizzleMode::k64KB_R_X) == 16 && block_log2(SwizzleMode::k256KB_D_X) == 18);
  CHECK(!is_xor_mode(SwizzleMode::k64KB_D) && is_xor_mode(SwizzleMode::k64KB_D_T) && is_xor_mode(SwizzleMode::k4KB_D_X));
  CHECK(__builtin_strcmp(swizzle_mode_name(SwizzleMode::k256KB_R_X), "256KB_R_X") == 0);
  CHECK(__builtin_strcmp(swizzle_mode_name(static_cast<SwizzleMode>(3)), "invalid") == 0);

  // The "valid for" column.
  CHECK(mode_allowed(SwizzleMode::kLinear, ResourceType::k1D, 0) && mode_allowed(SwizzleMode::k64KB_R_X, ResourceType::k1D, 0));
  CHECK(!mode_allowed(SwizzleMode::k256KB_R_X, ResourceType::k1D, 0) && !mode_allowed(SwizzleMode::k64KB_D, ResourceType::k1D, 0));
  CHECK(mode_allowed(SwizzleMode::k256B_D, ResourceType::k2D, 0) && !mode_allowed(SwizzleMode::k256B_D, ResourceType::k3D, 0));
  CHECK(!mode_allowed(SwizzleMode::k64KB_S_X, ResourceType::k2D, 0) && mode_allowed(SwizzleMode::k64KB_S_X, ResourceType::k3D, 0));
  CHECK(mode_allowed(SwizzleMode::k64KB_D_X, ResourceType::k3D, 0) && !mode_allowed(SwizzleMode::k256KB_D_X, ResourceType::k3D, 0));
  CHECK(mode_allowed(SwizzleMode::k256KB_Z_X, ResourceType::k3D, 0) && !mode_allowed(SwizzleMode::k4KB_D, ResourceType::k3D, 0));
  CHECK(!mode_allowed(static_cast<SwizzleMode>(7), ResourceType::k2D, 0));
  // Depth only in Z_X, DCC only in R_X, PRT only in 4 KiB / 64 KiB modes without _X.
  CHECK(mode_allowed(SwizzleMode::k64KB_Z_X, ResourceType::k2D, kUseDepthStencil) &&
        !mode_allowed(SwizzleMode::k64KB_R_X, ResourceType::k2D, kUseDepthStencil));
  CHECK(mode_allowed(SwizzleMode::k256KB_R_X, ResourceType::k2D, kUseDcc) && !mode_allowed(SwizzleMode::k64KB_D_X, ResourceType::k2D, kUseDcc));
  CHECK(mode_allowed(SwizzleMode::k64KB_D_T, ResourceType::k2D, kUsePrt) && mode_allowed(SwizzleMode::k4KB_S, ResourceType::k3D, kUsePrt));
  CHECK(!mode_allowed(SwizzleMode::k64KB_D_X, ResourceType::k2D, kUsePrt) && !mode_allowed(SwizzleMode::k256KB_D_X, ResourceType::k2D, kUsePrt));
  CHECK(is_thick(SwizzleMode::k64KB_D_X, ResourceType::k3D) && !is_thick(SwizzleMode::k64KB_D_X, ResourceType::k2D) &&
        !is_thick(SwizzleMode::k64KB_R_X, ResourceType::k3D));
}

void test_block_extent() {
  auto e = block_extent(SwizzleMode::k64KB_R_X, ResourceType::k2D, 2, 0);
  CHECK(e.has_value() && e.value().width_log2 == 7 && e.value().height_log2 == 7);
  e = block_extent(SwizzleMode::k64KB_Z_X, ResourceType::k2D, 2, 1);   // n = 13, odd sample log2, even block: w = 0
  CHECK(e.has_value() && e.value().width_log2 == 6 && e.value().height_log2 == 7);
  e = block_extent(SwizzleMode::k4KB_S, ResourceType::k3D, 0, 0);
  CHECK(e.has_value() && e.value().width_log2 == 4 && e.value().height_log2 == 4 && e.value().depth_log2 == 4);
  e = block_extent(SwizzleMode::k256KB_S_X, ResourceType::k3D, 0, 0);
  CHECK(e.has_value() && e.value().width_log2 == 6 && e.value().height_log2 == 6 && e.value().depth_log2 == 6);
  e = block_extent(SwizzleMode::k64KB_S, ResourceType::k3D, 2, 0);
  CHECK(e.has_value() && e.value().width_log2 == 5 && e.value().height_log2 == 5 && e.value().depth_log2 == 4);
  CHECK(!block_extent(SwizzleMode::kLinear, ResourceType::k2D, 2, 0));
  CHECK(!block_extent(SwizzleMode::k64KB_D_X, ResourceType::k2D, 2, 1));   // MSAA only in Z_X / R_X
  CHECK(!block_extent(SwizzleMode::k64KB_R_X, ResourceType::k2D, 5, 0));
  CHECK(!block_extent(SwizzleMode::k64KB_R_X, ResourceType::k2D, 2, 4));
  // Every block holds exactly its bytes.
  for (SwizzleMode m : kAllModes) {
    for (uint32_t t = 0; t < 3; ++t) {
      for (uint32_t el = 0; el < 5; ++el) {
        for (uint32_t s = 0; s < 4; ++s) {
          const auto x = block_extent(m, static_cast<ResourceType>(t), el, s);
          if (x) CHECK(x.value().width_log2 + x.value().height_log2 + x.value().depth_log2 + el + s == block_log2(m));
        }
      }
    }
  }
}

// The configurations the swizzle rows are labelled with (pipes_log2, packers_log2), one per label group.
std::vector<PipeConfig> labelled_configs() {
  std::vector<PipeConfig> out;
  for (uint32_t r = 0; r < tables::kRowsPerTable; r += 5) {
    const auto& l = tables::kRowLabels[r];
    for (uint32_t pk = l.packers_low; pk <= l.packers_high; pk <<= 1) {
      out.push_back(PipeConfig{static_cast<uint32_t>(__builtin_ctz(l.pipes)), static_cast<uint32_t>(__builtin_ctz(pk))});
    }
  }
  return out;
}

// Every equation maps the elements of one block (and its samples) one to one onto the block.
bool equation_is_bijective(SwizzleMode m, ResourceType t, uint32_t el, uint32_t s, PipeConfig c) {
  const auto eq = swizzle_equation(m, t, el, s, c);
  const auto ext = block_extent(m, t, el, s);
  if (!eq || !ext) return false;
  const uint32_t b = block_log2(m);
  std::vector<uint8_t> seen(size_t{1} << (b - el), 0);
  const uint32_t w = 1u << ext.value().width_log2, h = 1u << ext.value().height_log2, d = 1u << ext.value().depth_log2;
  for (uint32_t z = 0; z < d; ++z) {
    for (uint32_t y = 0; y < h; ++y) {
      for (uint32_t x = 0; x < w; ++x) {
        for (uint32_t smp = 0; smp < (1u << s); ++smp) {
          const uint64_t off = eq.value().evaluate(x, y, z, smp);
          if ((off & ((1u << el) - 1)) != 0 || (off >> b) != 0) return false;
          uint8_t& slot = seen[off >> el];
          if (slot) return false;
          slot = 1;
        }
      }
    }
  }
  return true;
}

void test_equations() {
  const std::vector<PipeConfig> configs = labelled_configs();
  CHECK(configs.size() == 17);   // 15 label groups, two of them (2 and 4 pipes) for 1-2 packers
  uint32_t checked = 0, failed = 0;
  for (SwizzleMode m : kAllModes) {
    if (m == SwizzleMode::kLinear) continue;
    for (uint32_t t = 0; t < 3; ++t) {
      const ResourceType type = static_cast<ResourceType>(t);
      if (!mode_allowed(m, type, 0) || (type == ResourceType::k1D)) continue;
      for (size_t ci = 0; ci < configs.size(); ++ci) {
        if (!is_xor_mode(m) && ci != 0) continue;
        for (uint32_t el = 0; el < 5; ++el) {
          for (uint32_t s = 0; s < 4; ++s) {
            if (!block_extent(m, type, el, s)) continue;
            ++checked;
            if (!equation_is_bijective(m, type, el, s, configs[ci])) {
              ++failed;
              printf("not a bijection: %s type %u elem %u samples %u pipes %u packers %u\n", swizzle_mode_name(m), t, el, s,
                     configs[ci].pipes_log2, configs[ci].packers_log2);
            }
          }
        }
      }
    }
  }
  printf("swizzle equations walked: %u\n", checked);
  CHECK(checked > 300 && failed == 0);

  // Spot values of the companion: 4K_D, 1 pipe, 4 bpe = "0 0 X0 Y0 X1 Y1 X2 Y2 Y3 X3 Y4 X4".
  const auto eq = swizzle_equation(SwizzleMode::k4KB_D, ResourceType::k2D, 2, 0, PipeConfig{0, 0});
  CHECK(eq.has_value() && eq.value().bits() == 12);
  if (eq) {
    CHECK(eq.value().evaluate(1, 0, 0, 0) == 4 && eq.value().evaluate(0, 1, 0, 0) == 8 && eq.value().evaluate(8, 0, 0, 0) == 512 &&
          eq.value().evaluate(0, 8, 0, 0) == 256 && eq.value().evaluate(16, 0, 0, 0) == 2048);
    CHECK(eq.value().mask(0) == 0 && eq.value().mask(2) == 1 && eq.value().mask(3) == (uint64_t{1} << 16) && eq.value().mask(40) == 0);
  }
  // 64K_ZR_X_1xaa, 2 pipes (1-2 PKRs), 1 bpe: bit 8 = Z0^X4^Y4.
  const auto zr = swizzle_equation(SwizzleMode::k64KB_R_X, ResourceType::k2D, 0, 0, PipeConfig{1, 0});
  CHECK(zr.has_value() && zr.value().mask(8) == ((uint64_t{1} << 32) | (1u << 4) | (uint64_t{1} << 20)));
  // 64K_ZR_X_2xaa, 1 pipe, 1 bpe: bit 0 is the sample.
  const auto aa = swizzle_equation(SwizzleMode::k64KB_Z_X, ResourceType::k2D, 0, 1, PipeConfig{0, 0});
  CHECK(aa.has_value() && aa.value().mask(0) == (uint64_t{1} << 48) && aa.value().evaluate(0, 0, 0, 1) == 1);
  // 64KB_D_X on a 3D resource takes the thick 64K_D3_X table: bit 2 = Z0 for 1 bpe.
  const auto d3 = swizzle_equation(SwizzleMode::k64KB_D_X, ResourceType::k3D, 0, 0, PipeConfig{0, 0});
  CHECK(d3.has_value() && d3.value().mask(2) == (uint64_t{1} << 32));
  // A configuration the tables do not have: 8 pipes with one packer (only "8 pipes (2 PKRs)" exists), packers beyond 32.
  CHECK(!swizzle_row(SwizzleMode::k64KB_R_X, 2, PipeConfig{3, 0}) && swizzle_row(SwizzleMode::k64KB_R_X, 2, PipeConfig{3, 1}));
  CHECK(!swizzle_row(SwizzleMode::k64KB_R_X, 2, PipeConfig{6, 6}) && !swizzle_row(SwizzleMode::k64KB_R_X, 2, PipeConfig{7, 0}));
  CHECK(swizzle_row(SwizzleMode::k64KB_D, 3, PipeConfig{3, 0}).value_or(99) == 3);   // non-XOR: elem_log2, any configuration
  // The color_base formula lands every labelled configuration on its own label.
  for (uint32_t r = 0; r < tables::kRowsPerTable; ++r) {
    const auto& l = tables::kRowLabels[r];
    for (uint32_t pk = l.packers_low; pk <= l.packers_high; pk <<= 1) {
      const PipeConfig c{static_cast<uint32_t>(__builtin_ctz(l.pipes)), static_cast<uint32_t>(__builtin_ctz(pk))};
      CHECK(swizzle_row(SwizzleMode::k4KB_D_X, static_cast<uint32_t>(__builtin_ctz(l.size)), c).value_or(999) == r);
    }
  }
  for (uint32_t r = 5; r < 80; ++r) {
    const auto& l = tables::kDccRowLabels[r];
    for (uint32_t pk = l.packers_low; pk <= l.packers_high; pk <<= 1) {
      const PipeConfig c{static_cast<uint32_t>(__builtin_ctz(l.pipes)), static_cast<uint32_t>(__builtin_ctz(pk))};
      CHECK(dcc_row(SwizzleMode::k64KB_R_X, static_cast<uint32_t>(__builtin_ctz(l.size)), true, c).value_or(999) == r);
    }
  }
  for (uint32_t r = 4; r < 80; ++r) {
    const auto& l = tables::kHtileRowLabels[r];
    for (uint32_t pk = l.packers_low; pk <= l.packers_high; pk <<= 1) {
      const PipeConfig c{static_cast<uint32_t>(__builtin_ctz(l.pipes)), static_cast<uint32_t>(__builtin_ctz(pk))};
      CHECK(htile_row(static_cast<uint32_t>(__builtin_ctz(l.size)), true, c).value_or(999) == r);
    }
  }
}

void test_pipe_bank_xor() {
  CHECK(pipe_bank_xor_term(SwizzleMode::k64KB_R_X, 0xFF, PipeConfig{4, 3}) == 0xCF00);   // 4 pipe bits, 2 bank bits at 6..7
  CHECK(pipe_bank_xor_term(SwizzleMode::k4KB_D_X, 0xFF, PipeConfig{3, 1}) == 0x700);     // no bank bits
  CHECK(pipe_bank_xor_term(SwizzleMode::k4KB_D_X, 0xFF, PipeConfig{6, 5}) == 0xF00);     // masked to the block
  CHECK(pipe_bank_xor_term(SwizzleMode::k256KB_R_X, 0x3FF, PipeConfig{1, 0}) == 0x7900); // 1 pipe bit, 4 bank bits at 3..6
  CHECK(pipe_bank_xor_term(SwizzleMode::k64KB_D, 0xFF, PipeConfig{4, 3}) == 0);
  CHECK(pipe_bank_xor_term(SwizzleMode::kLinear, 0xFF, PipeConfig{4, 3}) == 0);
}

void test_element_address() {
  Surface lin{SwizzleMode::kLinear, ResourceType::k2D, 2, 0, {}, 0};
  LevelLayout level{0x100, 4096, 64, 16, false, 0, 0, 0};
  CHECK(element_address(lin, level, 3, 2, 1, 0).value_or(0) == 0x100 + 4096 + (2 * 64 + 3) * 4);
  CHECK(!element_address(lin, level, 64, 0, 0, 0));        // outside the pitch
  CHECK(!element_address(lin, level, 0, 16, 0, 0));        // outside the height
  CHECK(!element_address(lin, level, 0, 0, 0, 1));         // a sample of a single-sample surface
  lin.samples_log2 = 1;
  CHECK(!element_address(lin, level, 0, 0, 0, 0));         // MSAA linear

  // 64KB_D, 4 bpe: 128 x 128 blocks; the next block to the right is 64 KiB on, the next row of blocks pitch/128 blocks on.
  Surface d{SwizzleMode::k64KB_D, ResourceType::k2D, 2, 0, {}, 0};
  LevelLayout l2{0, 1u << 24, 256, 0, false, 0, 0, 0};
  const uint64_t a0 = element_address(d, l2, 5, 7, 0, 0).value_or(1);
  CHECK(a0 < 65536 && (a0 & 3) == 0);
  CHECK(element_address(d, l2, 5 + 128, 7, 0, 0).value_or(0) == a0 + 65536);
  CHECK(element_address(d, l2, 5, 7 + 128, 0, 0).value_or(0) == a0 + 2 * 65536);
  CHECK(element_address(d, l2, 5, 7, 2, 0).value_or(0) == a0 + 2 * (1ull << 24));
  LevelLayout bad_pitch = l2;
  bad_pitch.pitch = 200;
  CHECK(!element_address(d, bad_pitch, 0, 0, 0, 0));
  LevelLayout huge = l2;
  huge.slice_size = ~uint64_t{0} / 2;
  CHECK(!element_address(d, huge, 0, 0, 3, 0));            // overflow
  // A mip tail level adds its origin.
  LevelLayout tail{0x40000, 0, 128, 0, true, 32, 64, 0};
  const auto eq = swizzle_equation(SwizzleMode::k64KB_D, ResourceType::k2D, 2, 0, {});
  CHECK(element_address(d, tail, 1, 2, 0, 0).value_or(0) == 0x40000 + eq.value().evaluate(33, 66, 0, 0));
  // An S mode on a 2D resource is refused.
  Surface s2{SwizzleMode::k64KB_S, ResourceType::k2D, 2, 0, {}, 0};
  CHECK(!element_address(s2, l2, 0, 0, 0, 0));

  // Thick 64KB_S, 4 bpe: 32 x 32 x 16 blocks; slice 16 is the next slice id.
  Surface thick{SwizzleMode::k64KB_S, ResourceType::k3D, 2, 0, {}, 0};
  LevelLayout l3{0, 1u << 20, 64, 0, false, 0, 0, 0};
  const uint64_t t0 = element_address(thick, l3, 1, 1, 1, 0).value_or(0);
  CHECK(element_address(thick, l3, 1, 1, 17, 0).value_or(0) == t0 + (1u << 20));

  // XOR mode: the tile swizzle changes the address by the XOR term only.
  Surface x{SwizzleMode::k64KB_R_X, ResourceType::k2D, 2, 0, PipeConfig{4, 3}, 0};
  const uint64_t plain = element_address(x, l2, 9, 9, 0, 0).value_or(0);
  x.pipe_bank_xor = 0x2B;
  CHECK((element_address(x, l2, 9, 9, 0, 0).value_or(0) ^ plain) == pipe_bank_xor_term(x.mode, 0x2B, x.config));
  // MSAA: sample bits enter the equation; a tail is refused.
  Surface aa{SwizzleMode::k64KB_Z_X, ResourceType::k2D, 2, 2, PipeConfig{2, 1}, 0};
  CHECK(element_address(aa, l2, 0, 0, 0, 3).has_value() && !element_address(aa, l2, 0, 0, 0, 4));
  CHECK(!element_address(aa, tail, 0, 0, 0, 0));
  Surface bad_cfg = x;
  bad_cfg.config = PipeConfig{3, 0};
  CHECK(!element_address(bad_cfg, l2, 0, 0, 0, 0));
}

void test_metadata() {
  // DCC, not pipe-aligned, 1 bpe: equation 0 = "0 X4 Y4 X5 ...": x = 16 is nibble 2, byte 1.
  DccKeyPlace place{0, 0, 0, 12, 0};
  CHECK(dcc_key_address(SwizzleMode::k64KB_R_X, 0, false, PipeConfig{}, place, 16, 0).value_or(99) == 1);
  CHECK(dcc_key_address(SwizzleMode::k64KB_R_X, 0, false, PipeConfig{}, place, 0, 16).value_or(99) == 2);
  // Pipe-aligned, 2 pipes, 1 bpe (row 10, equation 5); pipe XOR bit 0 lands at byte bit 8.
  CHECK(dcc_row(SwizzleMode::k64KB_R_X, 0, true, PipeConfig{1, 0}).value_or(0) == 10);
  place.pipe_xor_bits = 1;
  CHECK(dcc_key_address(SwizzleMode::k64KB_R_X, 0, true, PipeConfig{1, 0}, place, 0, 0).value_or(0) == 0x100);
  place.pipe_xor_bits = 3;   // only log2(pipes) bits count
  CHECK(dcc_key_address(SwizzleMode::k64KB_R_X, 0, true, PipeConfig{1, 0}, place, 0, 0).value_or(0) == 0x100);
  DccKeyPlace composed{2, 0x10000, 3, 12, 0};
  CHECK(dcc_key_address(SwizzleMode::k256KB_R_X, 0, false, PipeConfig{}, composed, 16, 0).value_or(0) == 2 * 0x10000 + 3 * 4096 + 1);
  CHECK(!dcc_key_address(SwizzleMode::k64KB_D_X, 0, false, PipeConfig{}, place, 0, 0));   // DCC needs R_X
  DccKeyPlace overflow{0, 0, ~uint64_t{0}, 12, 0};
  CHECK(!dcc_key_address(SwizzleMode::k64KB_R_X, 0, false, PipeConfig{}, overflow, 0, 0));
  DccKeyPlace big{0, 0, 0, 21, 0};
  CHECK(!dcc_key_address(SwizzleMode::k64KB_R_X, 0, false, PipeConfig{}, big, 0, 0));
  CHECK(dcc_equation(SwizzleMode::k256KB_R_X, 4, true, PipeConfig{6, 5}).has_value());

  // HTILE: "0 0 0 X3 Y3 X4 Y4 ...": pixel x = 8 is nibble 8, byte 4.
  CHECK(htile_offset(0, true, PipeConfig{0, 0}, 8, 0, 0).value_or(0) == 4);
  CHECK(htile_offset(0, false, PipeConfig{}, 0, 8, 0).value_or(0) == 8);
  CHECK(htile_row(0, true, PipeConfig{1, 0}).value_or(0) == 8 && htile_row(3, true, PipeConfig{6, 5}).value_or(0) == 79);
  CHECK(!htile_row(4, true, PipeConfig{}) && !htile_row(0, true, PipeConfig{0, 5}));   // 1 pipe with 32 packers has no row
  // 2 pipes: equation 1, bit 9 = Z0^X4^Y4 (the slice enters).
  CHECK(htile_equation(0, true, PipeConfig{1, 0}).value().mask(9) == ((uint64_t{1} << 32) | (1u << 4) | (uint64_t{1} << 20)));
}

void test_dcc_control() {
  const ChipInfo& navi31 = chip_info(Chip::kNavi31);
  const ChipInfo& phoenix2 = chip_info(Chip::kPhoenix2);
  const ChipInfo& halo = chip_info(Chip::kStrixHalo);
  const ChipInfo& strix = chip_info(Chip::kStrixPoint);
  CHECK(dcc_image_store_allowed(navi31, DccSettings{false, true, DccBlock::k128B}));
  CHECK(dcc_image_store_allowed(navi31, DccSettings{true, true, DccBlock::k64B}));
  CHECK(!dcc_image_store_allowed(navi31, DccSettings{false, true, DccBlock::k256B}));
  CHECK(dcc_image_store_allowed(strix, DccSettings{false, true, DccBlock::k256B}));
  CHECK(!dcc_image_store_allowed(strix, DccSettings{true, false, DccBlock::k64B}));
  CHECK(min_compressed_block_bytes(navi31) == 32 && min_compressed_block_bytes(halo) == 32 && min_compressed_block_bytes(phoenix2) == 64 &&
        min_compressed_block_bytes(strix) == 64);
  const DccSettings s128{false, true, DccBlock::k128B};
  CHECK(cb_fdcc_control(navi31, s128, true, 2) == 0x00440428u);
  CHECK(cb_fdcc_control(navi31, s128, false, 2) == 0x00000428u);
  CHECK(cb_fdcc_control(phoenix2, s128, true, 2) == 0x0C440438u);
  CHECK(cb_fdcc_control(phoenix2, s128, true, 1) == 0x04440438u);
  CHECK(cb_fdcc_control(halo, DccSettings{true, true, DccBlock::k64B}, true, 0) == 0x04440608u);
}

void test_modifiers() {
  const ChipInfo& navi31 = chip_info(Chip::kNavi31);
  const ChipInfo& phoenix = chip_info(Chip::kPhoenix1);
  const ChipInfo& strix = chip_info(Chip::kStrixPoint);
  uint64_t list[kMaxModifiers] = {};
  // Strix Point (GFX11.5 APU), 4 pipes, 2 packers: 64KB_R_X only, five entries, then 4KB_D_X, 64KB_D, LINEAR.
  CHECK(supported_modifiers(strix, PipeConfig{2, 1}, ArrayView<uint64_t>(list, kMaxModifiers)) == 8);
  const uint64_t best = (uint64_t{2} << 56) | 4 | (27u << 8) | (1u << 13) | (1u << 15) | (1u << 17) | (2u << 18) | (2u << 21) | (1u << 27);
  CHECK(list[0] == best);
  CHECK(list[1] == ((best & ~(uint64_t{3} << 18)) | (1u << 18)));                                   // 128 B pipe-aligned
  CHECK(list[2] == ((best & ~(uint64_t{3} << 18) & ~(uint64_t{1} << 15)) | (1u << 18) | (1u << 14)));  // 128 B with retile
  CHECK(list[3] == ((best & ~(uint64_t{3} << 18) & ~(uint64_t{1} << 15)) | (1u << 14) | (1u << 16)));  // 64 B independent, retile
  CHECK(list[4] == ((uint64_t{2} << 56) | 4 | (27u << 8) | (2u << 21) | (1u << 27)));
  CHECK(list[5] == ((uint64_t{2} << 56) | 4 | (22u << 8) | (2u << 21) | (1u << 27)));
  CHECK(list[6] == ((uint64_t{2} << 56) | 1 | (10u << 8)) && list[7] == kModifierLinear);
  // Phoenix (GFX11 APU): no 256 B entry.
  CHECK(supported_modifiers(phoenix, PipeConfig{2, 1}, ArrayView<uint64_t>(list, kMaxModifiers)) == 7);
  // Navi 31, 32 pipes: 256KB_R_X first, both R_X modes.
  CHECK(supported_modifiers(navi31, PipeConfig{5, 4}, ArrayView<uint64_t>(list, kMaxModifiers)) == 11);
  CHECK(((list[0] >> 8) & 0x1F) == 31 && ((list[4] >> 8) & 0x1F) == 27 && ((list[0] >> 21) & 7) == 5);
  CHECK(supported_modifiers(navi31, PipeConfig{4, 3}, ArrayView<uint64_t>(list, kMaxModifiers)) == 11);
  CHECK(((list[0] >> 8) & 0x1F) == 27 && ((list[4] >> 8) & 0x1F) == 31);
  CHECK(((list[8] >> 21) & 7) == 4);   // 4KB_D_X: min(log2 pipes, 12 - 8)
  uint64_t two[2] = {};
  CHECK(supported_modifiers(navi31, PipeConfig{4, 3}, ArrayView<uint64_t>(two, 2)) == 2 && two[0] == list[0]);

  // Encode / decode.
  const auto d = decode_modifier(best);
  CHECK(d.has_value() && d.value().tile == SwizzleMode::k64KB_R_X && d.value().dcc && d.value().dcc_pipe_align &&
        d.value().dcc_settings.max_compressed == DccBlock::k256B && d.value().pipe_xor_bits == 2 && d.value().packers_log2 == 1);
  CHECK(encode_modifier(d.value()) == best);
  CHECK(decode_modifier(kModifierLinear).has_value() && decode_modifier(kModifierLinear).value().tile == SwizzleMode::kLinear);
  CHECK(!decode_modifier((uint64_t{1} << 56) | 4 | (27u << 8)));          // another vendor
  CHECK(!decode_modifier((uint64_t{2} << 56) | 3 | (27u << 8)));          // tile version 3
  CHECK(!decode_modifier((uint64_t{2} << 56) | 4 | (7u << 8)));           // mode 7 is not GFX11
  CHECK(!decode_modifier((uint64_t{2} << 56) | 4 | (27u << 8) | (1u << 13) | (3u << 18)));   // reserved block size
  CHECK(!decode_modifier((uint64_t{2} << 56) | 4 | (27u << 8) | (1u << 17)));                // DCC detail without DCC
  CHECK(!decode_modifier((uint64_t{2} << 56) | 4 | (27u << 8) | (1u << 24)));                // BANK_XOR_BITS
  CHECK(!decode_modifier((uint64_t{2} << 56) | 4 | (27u << 8) | (1u << 20)));                // DCC_CONSTANT_ENCODE

  // Import rules.
  CHECK(modifier_importable(kModifierLinear, false) && modifier_importable(best, true) && !modifier_importable(best, false));
  CHECK(modifier_importable(list[8], false) && modifier_importable((uint64_t{2} << 56) | 1 | (10u << 8), false));
  CHECK(!modifier_importable((uint64_t{2} << 56) | 4 | (9u << 8), false));                    // 64KB_S
  CHECK(!modifier_importable((uint64_t{2} << 56) | 4 | (26u << 8) | (1u << 13) | (1u << 17), true));   // DCC on D_X
  CHECK(!modifier_importable((uint64_t{2} << 56) | 1 | (27u << 8), false));                   // version 1 with an XOR mode
  CHECK(modifier_importable((uint64_t{2} << 56) | 4 | (31u << 8) | (1u << 13) | (1u << 17) | (1u << 18), true));

  // Bit flips: the decoder never accepts a value it would not encode the same way.
  uint64_t all[kMaxModifiers] = {};
  const uint32_t n = supported_modifiers(navi31, PipeConfig{5, 4}, ArrayView<uint64_t>(all, kMaxModifiers));
  uint32_t accepted = 0;
  for (uint32_t i = 0; i < n; ++i) {
    for (uint32_t bit = 0; bit < 64; ++bit) {
      const uint64_t v = all[i] ^ (uint64_t{1} << bit);
      const auto m = decode_modifier(v);
      if (m) {
        ++accepted;
        CHECK(encode_modifier(m.value()) == v);
      }
    }
  }
  CHECK(accepted > 0);
}

}  // namespace

int main() {
  test_modes();
  test_block_extent();
  test_equations();
  test_pipe_bank_xor();
  test_element_address();
  test_metadata();
  test_dcc_control();
  test_modifiers();
  if (g_failed) {
    printf("AmdNavi3xSurfaceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xSurfaceTest: all passed\n");
  return 0;
}
