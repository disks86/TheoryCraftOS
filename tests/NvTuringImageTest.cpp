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

// The NvTuring image layout code against docs/Hardware/Nvidia/TuringAndLater.md 9.4 and 9.8: GOB byte arrangements, block-linear
// addressing, the block-size choice, sparse shapes, mip/layer layout and its failure paths, multisample grids, linear pitch, DRM
// modifiers (round trip and every single-bit flip), the scanout lists, PTE kinds, COMPTAGLINE, the PLC rule, and tile/untile.
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"

using namespace hardware::nv_turing;

namespace {

void gobs() {
  const NvTuringGobType types[] = {NvTuringGobType::TuringColor2D, NvTuringGobType::Blackwell8Bit, NvTuringGobType::Blackwell16Bit};
  for (NvTuringGobType t : types) {
    bool seen[512] = {};
    uint32_t distinct = 0;
    for (uint32_t y = 0; y < 8; ++y) {
      for (uint32_t x = 0; x < 64; ++x) {
        const Optional<uint32_t> o = nv_turing_gob_offset(t, x, y);
        CHECK(o.has_value() && o.value() < 512);
        if (!o.has_value() || o.value() >= 512) continue;
        distinct += !seen[o.value()];
        seen[o.value()] = true;
        // Runs of the run length are contiguous.
        const uint32_t run = nv_turing_gob_run_bytes(t);
        if (x % run != 0) CHECK(o.value() == nv_turing_gob_offset(t, x - 1, y).value() + 1);
      }
    }
    CHECK(distinct == 512);
    CHECK(!nv_turing_gob_offset(t, 64, 0).has_value());
    CHECK(!nv_turing_gob_offset(t, 0, 8).has_value());
  }
  // The formulas of 9.8.
  CHECK(nv_turing_gob_offset(NvTuringGobType::TuringColor2D, 16, 0).value() == 64);
  CHECK(nv_turing_gob_offset(NvTuringGobType::TuringColor2D, 0, 4).value() == 128);
  CHECK(nv_turing_gob_offset(NvTuringGobType::TuringColor2D, 32, 0).value() == 256);
  CHECK(nv_turing_gob_offset(NvTuringGobType::TuringColor2D, 63, 7).value() == 511);
  CHECK(nv_turing_gob_offset(NvTuringGobType::TuringColor2D, 5, 3).value() == 53);
  CHECK(nv_turing_gob_offset(NvTuringGobType::Blackwell16Bit, 16, 0).value() == 128);
  CHECK(nv_turing_gob_offset(NvTuringGobType::Blackwell16Bit, 0, 4).value() == 64);
  CHECK(nv_turing_gob_offset(NvTuringGobType::Blackwell8Bit, 8, 0).value() == 64);
  CHECK(nv_turing_gob_offset(NvTuringGobType::Blackwell8Bit, 0, 1).value() == 8);
  CHECK(nv_turing_gob_offset(NvTuringGobType::Blackwell8Bit, 63, 7).value() == 511);
  CHECK(!nv_turing_gob_offset(NvTuringGobType::FermiZS, 0, 0).has_value());
  CHECK(!nv_turing_gob_offset(NvTuringGobType::BlackwellZ24, 0, 0).has_value());
  // GOB type choice.
  CHECK(nv_turing_gob_type(false, 4, NvTuringZsClass::None) == NvTuringGobType::TuringColor2D);
  CHECK(nv_turing_gob_type(false, 1, NvTuringZsClass::None) == NvTuringGobType::TuringColor2D);
  CHECK(nv_turing_gob_type(false, 4, NvTuringZsClass::Z32F) == NvTuringGobType::FermiZS);
  CHECK(nv_turing_gob_type(true, 1, NvTuringZsClass::None) == NvTuringGobType::Blackwell8Bit);
  CHECK(nv_turing_gob_type(true, 2, NvTuringZsClass::None) == NvTuringGobType::Blackwell16Bit);
  CHECK(nv_turing_gob_type(true, 8, NvTuringZsClass::None) == NvTuringGobType::TuringColor2D);
  CHECK(nv_turing_gob_type(true, 4, NvTuringZsClass::Z24S8) == NvTuringGobType::BlackwellZ24);
  CHECK(nv_turing_gob_type(true, 4, NvTuringZsClass::S8Z24) == NvTuringGobType::BlackwellZ24);
  CHECK(nv_turing_gob_type(true, 2, NvTuringZsClass::Z16) == NvTuringGobType::Blackwell16Bit);
}

void block_linear() {
  NvTuringTiling t;
  t.block_linear = true;
  t.x_log2 = 1;
  t.y_log2 = 1;
  t.z_log2 = 1;
  const uint64_t pitch = 256;   // 2 blocks of 128 bytes
  const uint32_t rows = 32;     // 2 blocks of 16 rows
  const uint32_t depth = 4;     // 2 blocks of 2 slices
  const uint64_t total = pitch * rows * depth;
  std::vector<uint8_t> seen(total, 0);
  uint64_t distinct = 0;
  for (uint32_t z = 0; z < depth; ++z) {
    for (uint32_t y = 0; y < rows; ++y) {
      for (uint64_t x = 0; x < pitch; ++x) {
        const Optional<uint64_t> o = nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, x, y, z);
        CHECK(o.has_value() && o.value() < total);
        if (!o.has_value() || o.value() >= total) continue;
        distinct += seen[o.value()] == 0;
        seen[o.value()] = 1;
      }
    }
  }
  CHECK(distinct == total);
  // Block order: x, then y, then z; GOBs inside a block x fastest, then y, then z.
  CHECK(nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, 64, 0, 0).value() == 512);
  CHECK(nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, 0, 8, 0).value() == 1024);
  CHECK(nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, 0, 0, 1).value() == 2048);
  CHECK(nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, 128, 0, 0).value() == 4096);
  CHECK(nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, 0, 16, 0).value() == 8192);
  CHECK(nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, 0, 0, 2).value() == 16384);
  // Failure paths.
  CHECK(!nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, 200, rows, 0, 0, 0).has_value());   // pitch not a block multiple
  CHECK(!nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, 20, 0, 0, 0).has_value());
  CHECK(!nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, pitch, 0, 0).has_value());
  CHECK(!nv_turing_block_linear_offset(t, NvTuringGobType::TuringColor2D, pitch, rows, 0, rows, 0).has_value());
  CHECK(!nv_turing_block_linear_offset(t, NvTuringGobType::FermiZS, pitch, rows, 0, 0, 0).has_value());
  NvTuringTiling bad = t;
  bad.y_log2 = 6;
  CHECK(!nv_turing_block_linear_offset(bad, NvTuringGobType::TuringColor2D, pitch, 512, 0, 0, 0).has_value());
  // Z slices.
  CHECK(nv_turing_z_slice_offset(t, pitch, rows, 0) == 0);
  CHECK(nv_turing_z_slice_offset(t, pitch, rows, 1) == 128 * 16);
  CHECK(nv_turing_z_slice_offset(t, pitch, rows, 2) == 16384);   // the next block row of slices: 4 blocks of 4096 bytes
  CHECK(nv_turing_z_slice_offset(t, pitch, rows, 3) == 16384 + 128 * 16);
}

void tiling_choice() {
  struct Row {
    uint32_t height;
    uint8_t y_log2;
  };
  static const Row heights[] = {{1, 0}, {10, 0}, {11, 1}, {21, 1}, {22, 2}, {42, 2}, {43, 3}, {85, 3}, {86, 4}, {4096, 4}};
  for (const Row& r : heights) {
    NvTuringTilingRequest q;
    q.height_pixels = r.height;
    q.level0_width_bytes = 4096;
    q.level0_height_rows = 4096;
    CHECK(nv_turing_choose_tiling(q).y_log2 == r.y_log2);
    CHECK(nv_turing_choose_tiling(q).block_linear);
  }
  struct DRow {
    uint32_t depth;
    uint8_t z_log2;
  };
  static const DRow depths[] = {{1, 0}, {2, 1}, {3, 2}, {5, 2}, {6, 3}, {10, 3}, {11, 4}, {64, 4}};
  for (const DRow& r : depths) {
    NvTuringTilingRequest q;
    q.dim = NvTuringImageDim::D3;
    q.depth = r.depth;
    q.level0_width_bytes = 4096;
    q.level0_height_rows = 4096;
    q.level0_depth = 64;
    CHECK(nv_turing_choose_tiling(q).z_log2 == r.z_log2);
    q.view_as_2d_slices = true;
    CHECK(nv_turing_choose_tiling(q).z_log2 == 0);
  }
  // Step 3: clamped to the level.
  NvTuringTilingRequest q;
  q.height_pixels = 100;
  q.level0_width_bytes = 4096;
  q.level0_height_rows = 9;   // two GOBs high
  CHECK(nv_turing_choose_tiling(q).y_log2 == 1);
  // Step 4: video.
  q.level0_height_rows = 4096;
  q.video = true;
  CHECK(nv_turing_choose_tiling(q).y_log2 == 1);
  // Step 5: shrink the taller of height and depth until the block fits.
  NvTuringTilingRequest s;
  s.dim = NvTuringImageDim::D3;
  s.height_pixels = 1000;
  s.depth = 1000;
  s.level0_width_bytes = 4096;
  s.level0_height_rows = 4096;
  s.level0_depth = 1000;
  s.max_block_bytes = 512 << 3;
  const NvTuringTiling r = nv_turing_choose_tiling(s);
  CHECK(r.block_bytes() <= (512u << 3));
  CHECK(r.y_log2 + r.z_log2 == 3);
  // Clamp: x_log2 drops when the level is narrower than the block.
  NvTuringTiling wide;
  wide.block_linear = true;
  wide.x_log2 = 1;
  CHECK(nv_turing_clamp_tiling(wide, 64, 8, 1).x_log2 == 0);
  NvTuringTiling linear;
  CHECK(nv_turing_clamp_tiling(linear, 1, 1, 1) == linear);
}

void sparse() {
  const uint32_t sizes[] = {1, 2, 4, 8, 16};
  for (uint32_t s : sizes) {
    const Optional<NvTuringTiling> t2 = nv_turing_sparse_tiling(NvTuringImageDim::D2, s);
    const Optional<NvTuringTiling> t3 = nv_turing_sparse_tiling(NvTuringImageDim::D3, s);
    CHECK(t2.has_value() && t2->block_bytes() == 65536 && t2->z_log2 == 0);
    CHECK(t3.has_value() && t3->block_bytes() == 65536);
  }
  CHECK(nv_turing_sparse_tiling(NvTuringImageDim::D2, 4)->height_rows() == 128);
  CHECK(nv_turing_sparse_tiling(NvTuringImageDim::D2, 4)->width_bytes() == 512);
  CHECK(nv_turing_sparse_tiling(NvTuringImageDim::D3, 1)->depth() == 32);
  CHECK(!nv_turing_sparse_tiling(NvTuringImageDim::D2, 3).has_value());
  CHECK(!nv_turing_sparse_tiling(NvTuringImageDim::D2, 32).has_value());
}

void layouts() {
  NvTuringImageDesc d;
  d.width = 256;
  d.height = 256;
  d.levels = 9;
  NvTuringImageLayout l;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::None);
  CHECK(l.level_count == 9);
  CHECK(l.tiling.y_log2 == 4 && l.tiling.x_log2 == 0);
  CHECK(l.levels[0].row_pitch == 1024 && l.levels[0].size == 1024 * 256);
  CHECK(l.levels[0].offset == 0 && l.levels[1].offset == l.levels[0].size);
  for (uint32_t i = 1; i < l.level_count; ++i) {
    CHECK(l.levels[i].offset == l.levels[i - 1].offset + l.levels[i - 1].size);
    CHECK(l.levels[i].row_pitch % l.levels[i].tiling.width_bytes() == 0);
    CHECK(l.levels[i].padded_rows % l.levels[i].tiling.height_rows() == 0);
    CHECK(l.levels[i].size % l.levels[i].tiling.block_bytes() == 0);
  }
  CHECK(l.levels[8].width_elements == 1 && l.levels[8].height_rows == 1 && l.levels[8].tiling.y_log2 == 0);
  CHECK(l.layer_stride % l.levels[0].tiling.block_bytes() == 0);
  CHECK(l.alignment == 8192 && l.size % l.alignment == 0);
  CHECK(l.tile_mode() == 0x40);
  // Layers.
  d.layers = 6;
  NvTuringImageLayout cube;
  CHECK(nv_turing_image_layout(d, &cube) == NvTuringLayoutError::None);
  CHECK(cube.size >= cube.layer_stride * 6 && cube.layer_stride == l.layer_stride);
  // 3D.
  NvTuringImageDesc v;
  v.dim = NvTuringImageDim::D3;
  v.width = 64;
  v.height = 64;
  v.depth = 16;
  v.levels = 3;
  NvTuringImageLayout vol;
  CHECK(nv_turing_image_layout(v, &vol) == NvTuringLayoutError::None);
  CHECK(vol.tiling.z_log2 == 4 && vol.levels[0].padded_depth == 16 && vol.levels[1].depth == 8 && vol.levels[1].tiling.z_log2 == 3);
  CHECK(vol.tile_mode() == ((3u << 4) | (4u << 8)));
  // Block-compressed (4x4, 16 bytes): 256x256 is 64x64 elements.
  NvTuringImageDesc bc;
  bc.width = 256;
  bc.height = 256;
  bc.element_bytes = 16;
  bc.block_width = 4;
  bc.block_height = 4;
  NvTuringImageLayout bcl;
  CHECK(nv_turing_image_layout(bc, &bcl) == NvTuringLayoutError::None);
  CHECK(bcl.levels[0].width_elements == 64 && bcl.levels[0].height_rows == 64 && bcl.levels[0].row_pitch == 1024);
  // MSAA: 4 samples doubles both sides.
  NvTuringImageDesc ms;
  ms.width = 100;
  ms.height = 50;
  ms.samples = 4;
  NvTuringImageLayout msl;
  CHECK(nv_turing_image_layout(ms, &msl) == NvTuringLayoutError::None);
  CHECK(msl.sample_width == 2 && msl.sample_height == 2 && msl.levels[0].width_elements == 200 && msl.levels[0].height_rows == 100);
  ms.samples = 8;
  CHECK(nv_turing_image_layout(ms, &msl) == NvTuringLayoutError::None);
  CHECK(msl.sample_width == 4 && msl.sample_height == 2);
  // Sparse: 64 KiB alignment and the mip tail.
  NvTuringImageDesc sp;
  sp.width = 1024;
  sp.height = 1024;
  sp.levels = 11;
  sp.sparse = true;
  NvTuringImageLayout spl;
  CHECK(nv_turing_image_layout(sp, &spl) == NvTuringLayoutError::None);
  CHECK(spl.alignment == 65536 && spl.size % 65536 == 0 && spl.tiling.block_bytes() == 65536);
  CHECK(spl.mip_tail_first_level == 4);   // the block is 128x128 texels; level 3 (128 wide) still fills it, level 4 does not
  // Linear.
  NvTuringImageDesc lin;
  lin.width = 100;
  lin.height = 10;
  lin.linear = true;
  NvTuringImageLayout linl;
  CHECK(nv_turing_image_layout(lin, &linl) == NvTuringLayoutError::None);
  CHECK(linl.levels[0].row_pitch == 512 && linl.size == 8192 && !linl.tiling.block_linear && linl.alignment == 4096);
  lin.explicit_row_pitch = 416;
  CHECK(nv_turing_image_layout(lin, &linl) == NvTuringLayoutError::None);
  CHECK(linl.levels[0].row_pitch == 416);
}

void layout_failures() {
  NvTuringImageLayout l;
  NvTuringImageDesc d;
  d.width = 0;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::BadArgument);
  d.width = 16;
  d.element_bytes = 0;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::BadArgument);
  d.element_bytes = 4;
  d.depth = 2;   // depth on a 2D image
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::BadArgument);
  d.depth = 1;
  d.levels = 17;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::TooManyLevels);
  d.levels = 2;
  d.samples = 4;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::BadSamples);
  d.levels = 1;
  d.samples = 3;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::BadSamples);
  d.samples = 1;
  d.explicit_row_pitch = 96;   // the computed block-linear pitch is 64
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::BadPitch);
  d.explicit_row_pitch = 0;
  d.sparse = true;
  d.element_bytes = 3;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::BadArgument);
  d.sparse = false;
  d.element_bytes = 16;
  d.width = 0xffffffffu;
  d.height = 0xffffffffu;
  d.layers = 0xffffffffu;
  CHECK(nv_turing_image_layout(d, &l) == NvTuringLayoutError::Overflow);
  NvTuringImageDesc lin;
  lin.linear = true;
  lin.levels = 2;
  CHECK(nv_turing_image_layout(lin, &l) == NvTuringLayoutError::BadArgument);
  lin.levels = 1;
  lin.width = 100;
  lin.explicit_row_pitch = 404;   // not a multiple of 32
  CHECK(nv_turing_image_layout(lin, &l) == NvTuringLayoutError::BadPitch);
  lin.explicit_row_pitch = 384;   // narrower than 400 bytes
  CHECK(nv_turing_image_layout(lin, &l) == NvTuringLayoutError::BadPitch);
}

void samples_and_pitch() {
  CHECK(nv_turing_sample_grid(1)->width == 1);
  CHECK(nv_turing_sample_grid(2)->width == 2 && nv_turing_sample_grid(2)->height == 1);
  CHECK(nv_turing_sample_grid(16)->width == 4 && nv_turing_sample_grid(16)->height == 4);
  CHECK(!nv_turing_sample_grid(0).has_value() && !nv_turing_sample_grid(32).has_value());
  CHECK(nv_turing_sample_position(2, NvTuringSampleLayout::Direct3D, 0)->width == 1);
  CHECK(nv_turing_sample_position(2, NvTuringSampleLayout::Plain, 0)->width == 0);
  CHECK(nv_turing_sample_position(8, NvTuringSampleLayout::Direct3D, 0)->width == 2);
  CHECK(nv_turing_sample_position(8, NvTuringSampleLayout::Direct3D, 7)->width == 3);
  CHECK(nv_turing_sample_position(4, NvTuringSampleLayout::Plain, 3)->height == 1);
  // Every layout places each sample on its own cell.
  const uint32_t counts[] = {2, 4, 8};
  for (uint32_t n : counts) {
    for (NvTuringSampleLayout lay : {NvTuringSampleLayout::Plain, NvTuringSampleLayout::Direct3D}) {
      bool used[16] = {};
      const NvTuringSampleGrid g = nv_turing_sample_grid(n).value();
      for (uint32_t s = 0; s < n; ++s) {
        const NvTuringSampleGrid p = nv_turing_sample_position(n, lay, s).value();
        CHECK(p.width < g.width && p.height < g.height);
        CHECK(!used[p.height * 4 + p.width]);
        used[p.height * 4 + p.width] = true;
      }
    }
  }
  CHECK(!nv_turing_sample_position(16, NvTuringSampleLayout::Plain, 0).has_value());
  CHECK(!nv_turing_sample_position(4, NvTuringSampleLayout::Plain, 4).has_value());
  CHECK(nv_turing_linear_pitch(1, 0).value() == 128);
  CHECK(nv_turing_linear_pitch(128, 0).value() == 128);
  CHECK(nv_turing_linear_pitch(129, 0).value() == 256);
  CHECK(nv_turing_linear_pitch(100, 160).value() == 160);
  CHECK(!nv_turing_linear_pitch(100, 96).has_value());
  CHECK(!nv_turing_linear_pitch(100, 120).has_value());
  CHECK(!nv_turing_linear_pitch(~uint64_t{0}, 0).has_value());
}

void modifiers() {
  // The documented example: Turing desktop, GENERIC_MEMORY, block height 4.
  NvTuringModifier m;
  m.y_log2 = 4;
  const uint64_t value = nv_turing_modifier_encode(m);
  CHECK(value == 0x0300000000606014ull);
  CHECK(nv_turing_modifier_decode(value).value() == m);
  // Round trip of every field combination.
  for (uint32_t sector = 0; sector < 4; ++sector) {
    for (uint32_t comp = 0; comp < 5; ++comp) {
      for (uint32_t gob = 0; gob < 3; ++gob) {
        NvTuringModifier x;
        x.sector_layout = static_cast<NvTuringSectorLayout>(sector);
        x.compression = static_cast<NvTuringCompression>(comp);
        x.gob_kind_version = static_cast<NvTuringGobKindVersion>(gob);
        x.pte_kind = static_cast<uint8_t>(sector * 37 + comp * 11 + gob);
        x.y_log2 = static_cast<uint8_t>((sector + comp) % 6);
        const Optional<NvTuringModifier> back = nv_turing_modifier_decode(nv_turing_modifier_encode(x));
        CHECK(back.has_value() && back.value() == x);
      }
    }
  }
  // Every single-bit flip either decodes to a modifier that encodes back to the flipped value or is refused.
  for (uint32_t bit = 0; bit < 64; ++bit) {
    const uint64_t flipped = value ^ (uint64_t{1} << bit);
    const Optional<NvTuringModifier> d = nv_turing_modifier_decode(flipped);
    if (d.has_value()) CHECK(nv_turing_modifier_encode(d.value()) == flipped);
    if (bit >= 28 || (bit >= 5 && bit <= 11) || bit == 4) CHECK(!d.has_value());
  }
  CHECK(!nv_turing_modifier_decode(kDrmModLinear).has_value());
  CHECK(!nv_turing_modifier_decode(kDrmModInvalid).has_value());
  CHECK(!nv_turing_modifier_decode(0x0100000000606014ull).has_value());   // another vendor
}

void scanout() {
  uint64_t list[8] = {};
  const uint32_t n = nv_turing_scanout_modifiers(false, 4, ArrayView<uint64_t>(list));
  CHECK(n == 7);
  CHECK(list[6] == kDrmModLinear);
  for (uint32_t i = 0; i < 6; ++i) {
    const NvTuringModifier m = nv_turing_modifier_decode(list[i]).value();
    CHECK(m.y_log2 == i && m.sector_layout == NvTuringSectorLayout::Desktop && m.pte_kind == hardware::nv_turing::kinds::kGenericMemory);
    CHECK(nv_turing_scanout_modifier_ok(false, 4, list[i]));
    CHECK(!nv_turing_scanout_modifier_ok(true, 1, list[i]));
  }
  CHECK(nv_turing_scanout_modifiers(true, 1, ArrayView<uint64_t>(list)) == 7);
  CHECK(nv_turing_modifier_decode(list[0])->sector_layout == NvTuringSectorLayout::Blackwell8Bpp);
  CHECK(nv_turing_scanout_modifier_ok(true, 1, list[0]));
  CHECK(nv_turing_scanout_modifiers(true, 2, ArrayView<uint64_t>(list)) == 7);
  CHECK(nv_turing_modifier_decode(list[0])->sector_layout == NvTuringSectorLayout::Blackwell16Bpp);
  CHECK(nv_turing_scanout_modifiers(true, 3, ArrayView<uint64_t>(list)) == 1);
  CHECK(list[0] == kDrmModLinear);
  uint64_t small[2] = {};
  CHECK(nv_turing_scanout_modifiers(false, 4, ArrayView<uint64_t>(small)) == 2);
  CHECK(nv_turing_scanout_modifier_ok(true, 3, kDrmModLinear));
  NvTuringModifier compressed;
  compressed.compression = NvTuringCompression::Rop3dOne;
  CHECK(!nv_turing_scanout_modifier_ok(false, 4, nv_turing_modifier_encode(compressed)));
  NvTuringModifier tall;
  tall.y_log2 = 6;
  CHECK(!nv_turing_scanout_modifier_ok(false, 4, nv_turing_modifier_encode(tall)));
}

void kinds_rules() {
  namespace k = hardware::nv_turing::kinds;
  CHECK(nv_turing_image_kind(NvTuringZsClass::None, false, false) == k::kGenericMemory);
  CHECK(nv_turing_image_kind(NvTuringZsClass::None, true, false) == k::kGenericMemoryCompressible);
  CHECK(nv_turing_image_kind(NvTuringZsClass::Z16, true, false) == 0xb);
  CHECK(nv_turing_image_kind(NvTuringZsClass::Z24S8, false, false) == 0x5);
  CHECK(nv_turing_image_kind(NvTuringZsClass::Z24S8, true, false) == 0xe);
  CHECK(nv_turing_image_kind(NvTuringZsClass::S8Z24, true, false) == 0xc);
  CHECK(nv_turing_image_kind(NvTuringZsClass::ZF32X24S8, false, false) == 0x4);
  CHECK(nv_turing_image_kind(NvTuringZsClass::Z32F, true, false) == 0x8);
  CHECK(nv_turing_image_kind(NvTuringZsClass::S8, true, false) == 0xa);
  CHECK(nv_turing_image_kind(NvTuringZsClass::Z24S8, true, true) == 0x8);
  CHECK(nv_turing_image_kind(NvTuringZsClass::S8, false, true) == 0x6);
  static const uint8_t fallback[16] = {0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x6, 0x6, 0x2, 0x1, 0x3, 0x4, 0x5, 0x7};
  for (uint32_t i = 0; i < 16; ++i) {
    CHECK(nv_turing_uncompressed_kind(static_cast<uint8_t>(i)) == fallback[i]);
    CHECK(!nv_turing_kind_compressible(nv_turing_uncompressed_kind(static_cast<uint8_t>(i))));
    CHECK(nv_turing_kind_compressible(static_cast<uint8_t>(i)) == (i >= 8 && i <= 0xe));
  }
  CHECK(nv_turing_uncompressed_kind(0x10) == k::kInvalid);
  CHECK(nv_turing_mapping_kind(0x8, false) == 0x6);
  CHECK(nv_turing_mapping_kind(0x8, true) == 0x8);
  CHECK(nv_turing_mapping_kind(0xf, true) == k::kInvalid);
  CHECK(nv_turing_mapping_kind(0x20, true) == k::kInvalid);
  CHECK(nv_turing_disable_plc_kind(0x8) == 0x9);
  CHECK(nv_turing_disable_plc_kind(0xb) == 0xb);
  CHECK(nv_turing_comptagline(0x164, 0).value() == 1);
  CHECK(nv_turing_comptagline(0x164, 0x30000).value() == 4);
  CHECK(!nv_turing_comptagline(0x172, 0).has_value());
  // GA102 PLC rule: the first 6 of every 384 64 KiB units with 48 slices.
  CHECK(nv_turing_page_excluded_from_plc(48, 0, 65536));
  CHECK(nv_turing_page_excluded_from_plc(48, 5 * 65536ull, 65536));
  CHECK(!nv_turing_page_excluded_from_plc(48, 6 * 65536ull, 65536));
  CHECK(nv_turing_page_excluded_from_plc(48, 384 * 65536ull, 65536));
  CHECK(!nv_turing_page_excluded_from_plc(40, 5 * 65536ull, 65536));
  CHECK(nv_turing_page_excluded_from_plc(24, 192 * 65536ull + 2 * 65536ull, 65536));
  CHECK(nv_turing_page_excluded_from_plc(48, 360 * 65536ull, 2 * 1024 * 1024));   // the 2 MiB page spans units 360..391, 384 among them
  CHECK(!nv_turing_page_excluded_from_plc(48, 352 * 65536ull, 2 * 1024 * 1024));  // 352..383
  CHECK(!nv_turing_page_excluded_from_plc(48, 32 * 65536ull, 2 * 1024 * 1024));
  CHECK(!nv_turing_page_excluded_from_plc(36, 0, 65536));
}

void tile_untile() {
  NvTuringTiledSurface s;
  s.tiling.block_linear = true;
  s.tiling.y_log2 = 1;
  s.tiling.x_log2 = 1;
  s.pitch_bytes = 256;
  s.height_rows = 32;
  s.depth = 1;
  std::vector<uint8_t> tiled(256 * 32, 0);
  std::vector<uint8_t> linear(200 * 20);
  for (size_t i = 0; i < linear.size(); ++i) linear[i] = static_cast<uint8_t>(i * 7 + 3);
  ByteView tv(tiled.data(), tiled.size());
  ConstByteView lv(linear.data(), linear.size());
  CHECK(nv_turing_tile(s, tv, lv, 200, 13, 5, 0, 190, 20));
  // Each byte lands where the addressing says.
  for (uint32_t r = 0; r < 20; ++r) {
    for (uint32_t c = 0; c < 190; c += 17) {
      const uint64_t o = nv_turing_block_linear_offset(s.tiling, s.gob, s.pitch_bytes, s.height_rows, 13 + c, 5 + r, 0).value();
      CHECK(tiled[o] == linear[r * 200 + c]);
    }
  }
  std::vector<uint8_t> back(200 * 20, 0);
  CHECK(nv_turing_untile(s, ConstByteView(tiled.data(), tiled.size()), ByteView(back.data(), back.size()), 200, 13, 5, 0, 190, 20));
  for (uint32_t r = 0; r < 20; ++r) {
    for (uint32_t c = 0; c < 190; ++c) CHECK(back[r * 200 + c] == linear[r * 200 + c]);
  }
  // Blackwell 8-bit GOBs (8-byte runs).
  NvTuringTiledSurface b = s;
  b.gob = NvTuringGobType::Blackwell8Bit;
  CHECK(nv_turing_tile(b, tv, lv, 200, 3, 0, 0, 100, 4));
  CHECK(tiled[nv_turing_block_linear_offset(b.tiling, b.gob, 256, 32, 50, 2, 0).value()] == linear[2 * 200 + 47]);
  // Failures.
  CHECK(!nv_turing_tile(s, tv, lv, 200, 100, 0, 0, 190, 1));                // past the pitch
  CHECK(!nv_turing_tile(s, tv, lv, 200, 0, 20, 0, 10, 20));                 // past the rows
  CHECK(!nv_turing_tile(s, tv, lv, 200, 0, 0, 1, 10, 1));                   // past the depth
  CHECK(!nv_turing_tile(s, tv, lv, 100, 0, 0, 0, 190, 1));                  // linear pitch narrower than a row
  CHECK(!nv_turing_tile(s, tv, lv, 200, 0, 0, 0, 200, 21));                 // past the linear buffer
  CHECK(!nv_turing_tile(s, tv.first(4096), lv, 200, 0, 0, 0, 10, 1));       // tiled buffer smaller than the level
  NvTuringTiledSurface zs = s;
  zs.gob = NvTuringGobType::FermiZS;
  CHECK(!nv_turing_tile(zs, tv, lv, 200, 0, 0, 0, 10, 1));
  NvTuringTiledSurface odd = s;
  odd.pitch_bytes = 200;
  CHECK(!nv_turing_tile(odd, tv, lv, 200, 0, 0, 0, 10, 1));
  CHECK(nv_turing_tile(s, tv, lv, 200, 0, 0, 0, 0, 0));                     // nothing to copy
}

}  // namespace

int main() {
  gobs();
  block_linear();
  tiling_choice();
  sparse();
  layouts();
  layout_failures();
  samples_and_pitch();
  modifiers();
  scanout();
  kinds_rules();
  tile_untile();
  return nvturingtest::report("NvTuringImageTest");
}
