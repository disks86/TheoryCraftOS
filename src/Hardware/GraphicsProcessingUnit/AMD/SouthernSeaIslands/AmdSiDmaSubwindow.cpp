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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDmaSubwindow.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSdmaPackets.hpp"

namespace hardware::amd_si {
namespace {

namespace g6 = reg::gfx6;
namespace g7 = reg::gfx7;

// 10.8: the COPY header's sub-command byte sits in bits 27:20.
constexpr uint32_t kDmaSubCommandShift = 20;
constexpr uint32_t kSubLinearPartial = 0x41;
constexpr uint32_t kSubLinearTiledPartial = 0x49;
constexpr uint32_t kSubTiledTiledPartial = 0x4D;
constexpr uint32_t gfx6_copy_header(uint32_t sub_command) { return g6::kDmaPacketCopy << 28 | sub_command << kDmaSubCommandShift; }

constexpr uint32_t sdma_copy_header(uint32_t sub_opcode) {
  return sdma::nop::kOp.place(g7::kSdmaOpcodeCopy) | sdma::nop::kSubOp.place(sub_opcode);
}

// Field limits (10.8: GFX6 field widths; 10.9: Mesa's GFX7 requirements).
constexpr uint32_t kGfx6CoordLimit = 1u << 14;        // x, y, width, height: 13:0 / 29:16
constexpr uint32_t kGfx6DepthLimit = 1u << 11;        // z and depth: 11 bits
constexpr uint32_t kGfx6PitchTilesLimit = 1u << 11;   // pitch in tiles - 1: 10:0
constexpr uint32_t kGfx6HeightLimit = 1u << 14;       // tiled height - 1: 29:16
constexpr uint32_t kGfx6SliceTilesLimit = 1u << 22;   // slice in tiles - 1: 21:0
constexpr uint32_t kGfx6RowPitchLimit = 1u << 19;     // row pitch in bytes: 31:13
constexpr uint64_t kGfx6SlicePitchLimit = uint64_t{1} << 32;  // slice pitch in bytes: one word
constexpr uint32_t kGfx6TileUnitLimit = 1u << 11;     // 0x4D x / 8, y / 8, width / 8, height / 8
constexpr uint32_t kGfx6WidthDefectBase = 0x4000;

constexpr uint32_t kSdmaSizeLimit = 16384;            // width and height below, pitches at most
constexpr uint32_t kSdmaDepthLimit = 2048;            // depth below
constexpr uint64_t kSdmaSlicePitchLimit = uint64_t{1} << 28;  // linear slice pitch at most
constexpr uint32_t kSdmaPitchTilesLimit = 1u << 11;   // pitch in tiles - 1 below
constexpr uint32_t kSdmaSliceTilesLimit = 1u << 22;   // slice in tiles - 1 below
constexpr uint32_t kSdmaMaxTileSplit = 4096;
constexpr uint32_t kSdmaEdge = 16384;                 // x + width, y + height must not equal it on the chips named in 10.9
constexpr uint32_t kTiledBaseAlignment = 256;

constexpr uint32_t kTileEdge = 8;                     // micro tile: 8 x 8 elements

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

bool is_power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }
uint32_t log2_exact(uint32_t v) { return static_cast<uint32_t>(__builtin_ctz(v)); }  // v != 0

bool valid_element_size(uint32_t bpe) { return is_power_of_two(bpe) && bpe <= 16; }

Generation chip_generation(Chip chip) { return chip_info(chip).generation; }
bool chip_bonaire_kaveri(Chip chip) { return chip == Chip::Bonaire || chip == Chip::Kaveri; }
// 10.9 names Kabini; Mullins is the same SDMA 2.0 engine of the Kabini family (see the status file).
bool chip_bonaire_kaveri_kabini(Chip chip) { return chip_bonaire_kaveri(chip) || chip == Chip::Kabini || chip == Chip::Mullins; }

// The byte offsets [first, end) of a box inside a linear surface, relative to its address; empty when the box leaves its rows, slices
// or mapped bytes, or the surface leaves the packets' address range.
Optional<DmaByteRange> linear_box(const DmaLinearSurface& s, DmaPoint at, DmaExtent e, uint32_t bpe, uint64_t address_limit) {
  if (e.width == 0 || e.height == 0 || e.depth == 0 || s.pitch == 0) [[unlikely]] return {};
  if (at.x > s.pitch || e.width > s.pitch - at.x) [[unlikely]] return {};
  if (s.slice_pitch >= kGfx6SlicePitchLimit || at.y >= kGfx6CoordLimit || e.height > kGfx6CoordLimit || at.z >= kGfx6CoordLimit ||
      e.depth > kGfx6CoordLimit) [[unlikely]] {
    return {};
  }
  const uint64_t rows = uint64_t{at.y} + e.height;
  if ((at.z != 0 || e.depth > 1) && rows * s.pitch > s.slice_pitch) [[unlikely]] return {};
  if (s.address >= address_limit || s.size > address_limit - s.address) [[unlikely]] return {};
  const uint64_t first = (uint64_t{at.z} * s.slice_pitch + uint64_t{at.y} * s.pitch + at.x) * bpe;
  const uint64_t end =
      ((uint64_t{at.z} + e.depth - 1) * s.slice_pitch + (rows - 1) * s.pitch + at.x + e.width) * bpe;
  if (end > s.size) [[unlikely]] return {};
  return DmaByteRange{first, end};
}

// The tiled level and the box inside it.
bool tiled_box_ok(const DmaTiledSurface& t, DmaPoint at, DmaExtent e, uint32_t bpe, uint64_t address_limit) {
  if (e.width == 0 || e.height == 0 || e.depth == 0) [[unlikely]] return false;
  if ((t.address & (kTiledBaseAlignment - 1)) != 0 || t.address >= address_limit) [[unlikely]] return false;
  if (t.pitch < kTileEdge || (t.pitch & (kTileEdge - 1)) != 0 || t.aligned_height < kTileEdge ||
      (t.aligned_height & (kTileEdge - 1)) != 0 || t.slices == 0) [[unlikely]] {
    return false;
  }
  if (at.x > t.pitch || e.width > t.pitch - at.x || at.y > t.aligned_height || e.height > t.aligned_height - at.y ||
      at.z > t.slices || e.depth > t.slices - at.z) [[unlikely]] {
    return false;
  }
  const uint64_t bytes = uint64_t{t.pitch} * t.aligned_height * bpe * t.slices;
  return bytes <= address_limit - t.address;
}

uint32_t slice_tiles(const DmaTiledSurface& t) {
  return static_cast<uint32_t>(uint64_t{t.pitch} * t.aligned_height / (kTileEdge * kTileEdge));
}

// Writes `count` packets of `words` words each (all or none).
void emit(AmdSiDmaWriter& writer, const uint32_t* packets, uint32_t words, uint32_t count) {
  if (!writer.ok()) [[unlikely]] return;
  if (uint64_t{words} * count > writer.remaining()) [[unlikely]] {
    writer.refuse();
    return;
  }
  writer.raw(ArrayView<const uint32_t>(packets, uint64_t{words} * count));
}

// --- GFX6 -------------------------------------------------------------------------------------------------------------------------

// Word 2 of 0x41 and word 8 of 0x49: address bits 39:32, swap 0, virtual-address flag 0, row pitch in bytes in 31:13.
uint32_t gfx6_linear_high_word(uint64_t address, uint32_t row_pitch_bytes) { return (hi(address) & 0xFF) | row_pitch_bytes << 13; }

void gfx6_linear(AmdSiDmaWriter& writer, uint32_t bpe, const DmaLinearSurface& dst, DmaPoint dst_at, const DmaLinearSurface& src,
                 DmaPoint src_at, DmaExtent e) {
  const Optional<DmaByteRange> s = linear_box(src, src_at, e, bpe, kGfx6PacketAddressLimit);
  const Optional<DmaByteRange> d = linear_box(dst, dst_at, e, bpe, kGfx6PacketAddressLimit);
  if (!s || !d) [[unlikely]] {
    writer.refuse();
    return;
  }
  const uint64_t src_first = src.address + s->first;
  const uint64_t dst_first = dst.address + d->first;
  const uint64_t src_row = uint64_t{src.pitch} * bpe;
  const uint64_t dst_row = uint64_t{dst.pitch} * bpe;
  // 10.8 field widths and PAL's alignment rule (both addresses and the row width in bytes multiples of 4).
  if (e.width >= kGfx6CoordLimit || e.height >= kGfx6CoordLimit || e.depth >= kGfx6DepthLimit || src_row >= kGfx6RowPitchLimit ||
      dst_row >= kGfx6RowPitchLimit || src.slice_pitch * bpe >= kGfx6SlicePitchLimit || dst.slice_pitch * bpe >= kGfx6SlicePitchLimit ||
      ((src_first | dst_first | (uint64_t{e.width} * bpe)) & 3) != 0) [[unlikely]] {
    writer.refuse();
    return;
  }
  const uint32_t log_bpe = log2_exact(bpe);
  const bool split = dma_gfx6_width_defect(e.width, bpe);
  const uint32_t widths[2] = {split ? e.width - kTileEdge : e.width, kTileEdge};
  uint32_t packets[18];
  const uint32_t count = split ? 2 : 1;
  uint64_t advance = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t* p = packets + i * 9;
    const uint64_t sa = src_first + advance;
    const uint64_t da = dst_first + advance;
    p[0] = gfx6_copy_header(kSubLinearPartial);  // PAL leaves the count 0
    p[1] = lo(sa) & 0xFFFFFFFCu;
    p[2] = gfx6_linear_high_word(sa, static_cast<uint32_t>(src_row));
    p[3] = static_cast<uint32_t>(src.slice_pitch * bpe);
    p[4] = lo(da) & 0xFFFFFFFCu;
    p[5] = gfx6_linear_high_word(da, static_cast<uint32_t>(dst_row));
    p[6] = static_cast<uint32_t>(dst.slice_pitch * bpe);
    p[7] = widths[i] | e.height << 16;
    p[8] = e.depth | log_bpe << 29;
    advance += uint64_t{widths[i]} * bpe;
  }
  emit(writer, packets, 9, count);
}

// The tiled words of 0x49 (words 1 to 6, with tiled x in word 5) and the GFX6 field checks of the tiled level.
bool gfx6_tiled_fields_ok(const DmaTiledSurface& t, DmaPoint at, DmaExtent e) {
  return t.pitch / kTileEdge - 1 < kGfx6PitchTilesLimit && t.aligned_height - 1 < kGfx6HeightLimit &&
         slice_tiles(t) - 1 < kGfx6SliceTilesLimit && at.x < kGfx6CoordLimit && at.y < kGfx6CoordLimit && at.z < kGfx6DepthLimit &&
         e.width < kGfx6CoordLimit && e.height < kGfx6CoordLimit && e.depth < kGfx6DepthLimit;
}

void gfx6_tiled(AmdSiDmaWriter& writer, uint32_t bpe, DmaTiledDirection direction, const DmaTiledSurface& tiled, DmaPoint tiled_at,
                const DmaLinearSurface& linear, DmaPoint linear_at, DmaExtent e) {
  const Optional<DmaTilingCodes> codes = dma_tiling_codes(Generation::Gfx6, tiled.tile);
  const Optional<DmaByteRange> l = linear_box(linear, linear_at, e, bpe, kGfx6PacketAddressLimit);
  if (!codes || !l || !tiled_box_ok(tiled, tiled_at, e, bpe, kGfx6PacketAddressLimit) || !gfx6_tiled_fields_ok(tiled, tiled_at, e))
      [[unlikely]] {
    writer.refuse();
    return;
  }
  const uint64_t linear_first = linear.address + l->first;
  const uint64_t row = uint64_t{linear.pitch} * bpe;
  // 10.8: the linear address's bits 1:0 are ignored; PAL: tiled x * bytes per element and the width in bytes multiples of 4.
  if (row >= kGfx6RowPitchLimit || linear.slice_pitch * bpe >= kGfx6SlicePitchLimit ||
      ((linear_first | (uint64_t{tiled_at.x} * bpe) | (uint64_t{e.width} * bpe)) & 3) != 0) [[unlikely]] {
    writer.refuse();
    return;
  }
  const uint32_t log_bpe = log2_exact(bpe);
  const uint32_t tiling = uint32_t{codes->macro_aspect} << 16 | uint32_t{codes->bank_width} << 18 | uint32_t{codes->bank_height} << 21 |
                          log_bpe << 24 | uint32_t{codes->array_mode} << 27 | static_cast<uint32_t>(direction) << 31;
  const bool split = dma_gfx6_width_defect(e.width, bpe);
  const uint32_t widths[2] = {split ? e.width - kTileEdge : e.width, kTileEdge};
  const uint32_t count = split ? 2 : 1;
  uint32_t packets[24];
  uint32_t x_advance = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t* p = packets + i * 12;
    const uint64_t la = linear_first + uint64_t{x_advance} * bpe;
    p[0] = gfx6_copy_header(kSubLinearTiledPartial);
    p[1] = static_cast<uint32_t>(tiled.address >> 8);
    p[2] = tiling;
    p[3] = (tiled.pitch / kTileEdge - 1) | (tiled.aligned_height - 1) << 16;
    p[4] = (slice_tiles(tiled) - 1) | uint32_t{codes->pipe_config} << 26;
    p[5] = (tiled_at.x + x_advance) | tiled_at.z << 18;
    p[6] = tiled_at.y | uint32_t{codes->tile_split} << 21 | uint32_t{codes->num_banks} << 25 | uint32_t{codes->micro} << 27;
    p[7] = lo(la) & 0xFFFFFFFCu;
    p[8] = gfx6_linear_high_word(la, static_cast<uint32_t>(row));
    p[9] = static_cast<uint32_t>(linear.slice_pitch * bpe);
    p[10] = widths[i] | e.height << 16;
    p[11] = e.depth;  // PAL leaves the element-size field 0: the size is in word 2
    x_advance += widths[i];
  }
  emit(writer, packets, 12, count);
}

bool same_tiling(const DmaTilingCodes& a, const DmaTilingCodes& b) {
  return a.array_mode == b.array_mode && a.micro == b.micro && a.tile_split == b.tile_split && a.bank_width == b.bank_width &&
         a.bank_height == b.bank_height && a.macro_aspect == b.macro_aspect && a.num_banks == b.num_banks;
}

void gfx6_tiled_to_tiled(AmdSiDmaWriter& writer, uint32_t bpe, const DmaTiledSurface& dst, DmaPoint dst_at, const DmaTiledSurface& src,
                         DmaPoint src_at, DmaExtent e) {
  const Optional<DmaTilingCodes> sc = dma_tiling_codes(Generation::Gfx6, src.tile);
  const Optional<DmaTilingCodes> dc = dma_tiling_codes(Generation::Gfx6, dst.tile);
  if (!sc || !dc || !same_tiling(*sc, *dc) || !tiled_box_ok(src, src_at, e, bpe, kGfx6PacketAddressLimit) ||
      !tiled_box_ok(dst, dst_at, e, bpe, kGfx6PacketAddressLimit) || !gfx6_tiled_fields_ok(src, src_at, e) ||
      !gfx6_tiled_fields_ok(dst, dst_at, e)) [[unlikely]] {
    writer.refuse();
    return;
  }
  // 10.8: x, y, width and height in tile units (multiples of 8, at most 11 bits once divided).
  const uint32_t units = src_at.x | src_at.y | dst_at.x | dst_at.y | e.width | e.height;
  if ((units & (kTileEdge - 1)) != 0 || e.width / kTileEdge >= kGfx6TileUnitLimit || e.height / kTileEdge >= kGfx6TileUnitLimit ||
      src_at.x / kTileEdge >= kGfx6TileUnitLimit || dst_at.x / kTileEdge >= kGfx6TileUnitLimit ||
      src_at.y / kTileEdge >= kGfx6TileUnitLimit || dst_at.y / kTileEdge >= kGfx6TileUnitLimit) [[unlikely]] {
    writer.refuse();
    return;
  }
  const uint32_t log_bpe = log2_exact(bpe);
  // Word 7 from the source's parameters (PAL), the swaps and the direction 0.
  const uint32_t tiling = uint32_t{sc->tile_split} << 3 | uint32_t{sc->num_banks} << 7 | uint32_t{sc->micro} << 9 |
                          uint32_t{sc->macro_aspect} << 16 | uint32_t{sc->bank_width} << 18 | uint32_t{sc->bank_height} << 21 |
                          log_bpe << 24 | uint32_t{sc->array_mode} << 27;
  const bool split = dma_gfx6_width_defect(e.width, bpe);
  const uint32_t widths[2] = {split ? e.width - kTileEdge : e.width, kTileEdge};
  const uint32_t count = split ? 2 : 1;
  uint32_t packets[26];
  uint32_t x_advance = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t* p = packets + i * 13;
    p[0] = gfx6_copy_header(kSubTiledTiledPartial);
    p[1] = static_cast<uint32_t>(src.address >> 8);
    p[2] = (src.pitch / kTileEdge - 1) | (src.aligned_height - 1) << 16;
    p[3] = (slice_tiles(src) - 1) | uint32_t{sc->pipe_config} << 26;
    p[4] = static_cast<uint32_t>(dst.address >> 8);
    p[5] = (dst.pitch / kTileEdge - 1) | (dst.aligned_height - 1) << 16;
    p[6] = (slice_tiles(dst) - 1) | uint32_t{dc->pipe_config} << 26;
    p[7] = tiling;
    // x / 8 in 13:3 is x itself (a multiple of 8) in 13:0; x / 8 in 29:19 is x << 16.
    p[8] = (dst_at.x + x_advance) | (src_at.x + x_advance) << 16;
    p[9] = dst_at.y | src_at.y << 16;
    p[10] = dst_at.z | src_at.z << 16;
    p[11] = widths[i] | e.height << 16;
    p[12] = e.depth;
    x_advance += widths[i];
  }
  emit(writer, packets, 13, count);
}

// --- GFX7 -------------------------------------------------------------------------------------------------------------------------

// 10.9: the GFX7 size limits of every sub-window copy, and the edge rule of the chips that need it.
bool sdma_extent_ok(DmaExtent e) { return e.width < kSdmaSizeLimit && e.height < kSdmaSizeLimit && e.depth < kSdmaDepthLimit; }
bool sdma_edge_ok(bool rule, DmaPoint at, DmaExtent e) {
  return !rule || (uint64_t{at.x} + e.width != kSdmaEdge && uint64_t{at.y} + e.height != kSdmaEdge);
}
// x and y in 14 bits, z in 12 bits (SDMA 2.0).
bool sdma_point_ok(DmaPoint at) {
  return sdma::copy_linear_subwin::kSrcX.fits(at.x) && sdma::copy_linear_subwin::kSrcY.fits(at.y) &&
         sdma::copy_linear_subwin::kSrcZ.fits(at.z);
}
bool sdma_linear_pitch_ok(const DmaLinearSurface& s) {
  return s.pitch <= kSdmaSizeLimit && s.slice_pitch >= 1 && s.slice_pitch <= kSdmaSlicePitchLimit;
}

uint32_t tiling_word(const DmaTilingCodes& c, uint32_t element_size) {
  namespace t = sdma::copy_tiled_subwin;
  return t::kElementSize.place(element_size) | t::kArrayMode.place(c.array_mode) | t::kMitMode.place(c.micro) |
         t::kTilesplitSize.place(c.tile_split) | t::kBankW.place(c.bank_width) | t::kBankH.place(c.bank_height) |
         t::kNumBank.place(c.num_banks) | t::kMatAspt.place(c.macro_aspect) | t::kPipeConfig.place(c.pipe_config);
}

bool sdma_tiled_ok(const DmaTiledSurface& t, DmaPoint at, DmaExtent e, uint32_t bpe) {
  return tiled_box_ok(t, at, e, bpe, kGfx7PacketAddressLimit) && sdma_point_ok(at) && t.pitch / kTileEdge - 1 < kSdmaPitchTilesLimit &&
         slice_tiles(t) - 1 < kSdmaSliceTilesLimit && t.tile.tile_split_bytes <= kSdmaMaxTileSplit;
}

void gfx7_linear(AmdSiDmaWriter& writer, Chip chip, uint32_t bpe, const DmaLinearSurface& dst, DmaPoint dst_at,
                 const DmaLinearSurface& src, DmaPoint src_at, DmaExtent e) {
  const bool edge_rule = chip_bonaire_kaveri(chip);
  if (!sdma_linear_pitch_ok(src) || !sdma_linear_pitch_ok(dst) || !sdma_extent_ok(e) || !sdma_point_ok(src_at) || !sdma_point_ok(dst_at) ||
      !sdma_edge_ok(edge_rule, src_at, e) || !sdma_edge_ok(edge_rule, dst_at, e) ||
      !linear_box(src, src_at, e, bpe, kGfx7PacketAddressLimit) || !linear_box(dst, dst_at, e, bpe, kGfx7PacketAddressLimit))
      [[unlikely]] {
    writer.refuse();
    return;
  }
  namespace c = sdma::copy_linear_subwin;
  static_assert(c::kWords == 13);
  uint32_t p[c::kWords] = {};
  p[0] = sdma_copy_header(g7::kSdmaOpcodeCopy_SdmaCopySubOpcodeLinearSubWindow) | c::kElementsize.place(log2_exact(bpe));
  p[1] = lo(src.address);
  p[2] = hi(src.address);
  p[3] = c::kSrcX.place(src_at.x) | c::kSrcY.place(src_at.y);
  p[4] = c::kSrcZ.place(src_at.z) | c::kSrcPitch.place(src.pitch - 1);
  p[5] = c::kSrcSlicePitch.place(src.slice_pitch - 1);
  p[6] = lo(dst.address);
  p[7] = hi(dst.address);
  p[8] = c::kDstX.place(dst_at.x) | c::kDstY.place(dst_at.y);
  p[9] = c::kDstZ.place(dst_at.z) | c::kDstPitch.place(dst.pitch - 1);
  p[10] = c::kDstSlicePitch.place(dst.slice_pitch - 1);
  p[11] = c::kRectX.place(e.width) | c::kRectY.place(e.height);  // GFX7: plain values
  p[12] = c::kRectZ.place(e.depth);                              // swaps 0
  emit(writer, p, c::kWords, 1);
}

void gfx7_tiled(AmdSiDmaWriter& writer, Chip chip, uint32_t bpe, DmaTiledDirection direction, const DmaTiledSurface& tiled,
                DmaPoint tiled_at, const DmaLinearSurface& linear, DmaPoint linear_at, DmaExtent e) {
  const Optional<DmaTilingCodes> codes = dma_tiling_codes(Generation::Gfx7, tiled.tile);
  const uint32_t multiple = bpe >= 4 ? 1 : 4 / bpe;
  const bool bad_multiple = (linear.pitch % multiple) != 0 || (linear_at.x % multiple) != 0 || (tiled_at.x % multiple) != 0 ||
                            (e.width % multiple) != 0;
  const bool pitch_quirk = chip_bonaire_kaveri(chip) && linear.pitch == kSdmaSizeLimit && bpe == 16;
  if (!codes || tiled.tile.micro == MicroTileType::Rotated || bad_multiple || pitch_quirk || (linear.address & 3) != 0 ||
      !sdma_linear_pitch_ok(linear) || !sdma_extent_ok(e) || !sdma_point_ok(linear_at) || !sdma_tiled_ok(tiled, tiled_at, e, bpe) ||
      !sdma_edge_ok(chip_bonaire_kaveri_kabini(chip), tiled_at, e) || !linear_box(linear, linear_at, e, bpe, kGfx7PacketAddressLimit))
      [[unlikely]] {
    writer.refuse();
    return;
  }
  // 10.9: the engine reads and writes the linear surface in units of the granularity; that range must be mapped.
  const Optional<DmaByteRange> range = sdma_tiled_linear_range(tiled.tile.micro, bpe, linear, linear_at, tiled_at.x, e);
  if (!range || range->end - linear.address > linear.size) [[unlikely]] {
    writer.refuse();
    return;
  }
  namespace t = sdma::copy_tiled_subwin;
  static_assert(t::kWords == 14);
  uint32_t p[t::kWords] = {};
  p[0] = sdma_copy_header(g7::kSdmaOpcodeCopy_SdmaCopySubOpcodeTiledSubWindow) | t::kDetile.place(static_cast<uint32_t>(direction));
  p[1] = lo(tiled.address);
  p[2] = hi(tiled.address);
  p[3] = t::kTiledX.place(tiled_at.x) | t::kTiledY.place(tiled_at.y);
  p[4] = t::kTiledZ.place(tiled_at.z) | t::kPitchInTile.place(tiled.pitch / kTileEdge - 1);
  p[5] = t::kSlicePitch.place(slice_tiles(tiled) - 1);
  p[6] = tiling_word(*codes, log2_exact(bpe));
  p[7] = lo(linear.address);
  p[8] = hi(linear.address);
  p[9] = t::kLinearX.place(linear_at.x) | t::kLinearY.place(linear_at.y);
  p[10] = t::kLinearZ.place(linear_at.z) | t::kLinearPitch.place(linear.pitch - 1);
  p[11] = t::kLinearSlicePitch.place(linear.slice_pitch - 1);
  p[12] = t::kRectX.place(e.width) | t::kRectY.place(e.height);
  p[13] = t::kRectZ.place(e.depth);
  emit(writer, p, t::kWords, 1);
}

// 10.9: a tile-to-tile rectangle side that is not a multiple of 8 may be rounded up when the rectangle ends at the destination's edge.
Optional<uint32_t> t2t_side(uint32_t size, uint32_t dst_start, uint32_t dst_edge) {
  if ((size & (kTileEdge - 1)) == 0) return size;
  if (uint64_t{dst_start} + size != dst_edge) [[unlikely]] return {};
  return (size + kTileEdge - 1) & ~(kTileEdge - 1);
}

void gfx7_tiled_to_tiled(AmdSiDmaWriter& writer, Chip chip, uint32_t bpe, const DmaTiledSurface& dst, DmaPoint dst_at,
                         const DmaTiledSurface& src, DmaPoint src_at, DmaExtent extent) {
  const Optional<uint32_t> width = t2t_side(extent.width, dst_at.x, dst.width);
  const Optional<uint32_t> height = t2t_side(extent.height, dst_at.y, dst.height);
  const Optional<DmaTilingCodes> sc = dma_tiling_codes(Generation::Gfx7, src.tile);
  const Optional<DmaTilingCodes> dc = dma_tiling_codes(Generation::Gfx7, dst.tile);
  if (!width || !height || !sc || !dc || sc->micro != dc->micro) [[unlikely]] {
    writer.refuse();
    return;
  }
  const DmaExtent e{*width, *height, extent.depth};
  const bool edge_rule = chip_bonaire_kaveri_kabini(chip);
  if (((src_at.x | src_at.y | dst_at.x | dst_at.y) & (kTileEdge - 1)) != 0 || !sdma_extent_ok(e) || !sdma_tiled_ok(src, src_at, e, bpe) ||
      !sdma_tiled_ok(dst, dst_at, e, bpe) || !sdma_edge_ok(edge_rule, src_at, e) || !sdma_edge_ok(edge_rule, dst_at, e)) [[unlikely]] {
    writer.refuse();
    return;
  }
  namespace t = sdma::copy_t2t;
  static_assert(t::kWords == 15);
  uint32_t p[t::kWords] = {};
  p[0] = sdma_copy_header(g7::kSdmaOpcodeCopy_SdmaCopySubOpcodeT2tSubWindow);
  p[1] = lo(src.address);
  p[2] = hi(src.address);
  p[3] = t::kSrcX.place(src_at.x) | t::kSrcY.place(src_at.y);
  p[4] = t::kSrcZ.place(src_at.z) | t::kSrcPitchInTile.place(src.pitch / kTileEdge - 1);
  p[5] = t::kSrcSlicePitch.place(slice_tiles(src) - 1);
  p[6] = tiling_word(*sc, log2_exact(bpe));
  p[7] = lo(dst.address);
  p[8] = hi(dst.address);
  p[9] = t::kDstX.place(dst_at.x) | t::kDstY.place(dst_at.y);
  p[10] = t::kDstZ.place(dst_at.z) | t::kDstPitchInTile.place(dst.pitch / kTileEdge - 1);
  p[11] = t::kDstSlicePitch.place(slice_tiles(dst) - 1);
  p[12] = tiling_word(*dc, 0);  // dst_element_size: Mesa writes 0 (10.9)
  p[13] = t::kRectX.place(e.width) | t::kRectY.place(e.height);
  p[14] = t::kRectZ.place(e.depth);
  emit(writer, p, t::kWords, 1);
}

// The tile-to-tile and tiled sub-window words share the tiling-word layout.
static_assert(sdma::copy_t2t::kSrcArrayMode.shift == sdma::copy_tiled_subwin::kArrayMode.shift);
static_assert(sdma::copy_t2t::kDstPipeConfig.shift == sdma::copy_tiled_subwin::kPipeConfig.shift);
static_assert(sdma::copy_t2t::kDstElementSize.shift == sdma::copy_tiled_subwin::kElementSize.shift);

}  // namespace

DmaTiledSurface dma_tiled_level(uint64_t surface_base, const LevelLayout& level) {
  DmaTiledSurface t;
  t.address = surface_base + level.offset;
  t.width = level.width;
  t.height = level.height_unaligned;
  t.pitch = level.pitch;
  t.aligned_height = level.height;
  t.slices = level.slices;
  t.tile = level.tile;
  return t;
}

Optional<DmaTilingCodes> dma_tiling_codes(Generation generation, const TileInfo& tile) {
  if (array_mode_is_linear(tile.array_mode)) [[unlikely]] return {};
  const uint32_t micro = static_cast<uint32_t>(tile.micro);
  const uint32_t micro_limit = generation == Generation::Gfx6 ? 3 : 4;
  if (micro > micro_limit || tile.pipe_config >= 32) [[unlikely]] return {};
  if (!is_power_of_two(tile.tile_split_bytes) || tile.tile_split_bytes < 64 || tile.tile_split_bytes > 4096) [[unlikely]] return {};
  if (!is_power_of_two(tile.banks) || tile.banks < 2 || tile.banks > 16) [[unlikely]] return {};
  if (!is_power_of_two(tile.bank_width) || tile.bank_width > 8 || !is_power_of_two(tile.bank_height) || tile.bank_height > 8 ||
      !is_power_of_two(tile.macro_aspect) || tile.macro_aspect > 8) [[unlikely]] {
    return {};
  }
  DmaTilingCodes c;
  c.array_mode = static_cast<uint8_t>(tile.array_mode);
  c.micro = static_cast<uint8_t>(micro);
  c.pipe_config = tile.pipe_config;
  c.tile_split = static_cast<uint8_t>(log2_exact(tile.tile_split_bytes / 64));
  c.bank_width = static_cast<uint8_t>(log2_exact(tile.bank_width));
  c.bank_height = static_cast<uint8_t>(log2_exact(tile.bank_height));
  c.macro_aspect = static_cast<uint8_t>(log2_exact(tile.macro_aspect));
  c.num_banks = static_cast<uint8_t>(log2_exact(tile.banks) - 1);
  return c;
}

bool dma_gfx6_width_defect(uint32_t width, uint32_t bytes_per_element) {
  if (!valid_element_size(bytes_per_element) || width == 0) return false;
  const uint32_t m = kGfx6WidthDefectBase >> log2_exact(bytes_per_element);
  return width % m == 0;
}

uint32_t sdma_linear_granularity(MicroTileType micro, uint32_t bpe) {
  if (!valid_element_size(bpe)) [[unlikely]] return 0;
  // 10.9, in integer arithmetic as Mesa computes it (bits = 8 * bpe), at least 1.
  const uint32_t bits = 8 * bpe;
  uint32_t g = 0;
  switch (micro) {
    case MicroTileType::Display: g = (bpe == 1 ? 64 : 128) / bits; break;
    case MicroTileType::Thin:
    case MicroTileType::Depth: g = (bpe <= 2 ? 64 : bpe <= 8 ? 128 : 256) / bits; break;
    case MicroTileType::Rotated:
    case MicroTileType::Thick: return 0;
  }
  return g == 0 ? 1 : g;
}

Optional<DmaByteRange> sdma_tiled_linear_range(MicroTileType micro, uint32_t bpe, const DmaLinearSurface& linear, DmaPoint linear_at,
                                               uint32_t tiled_x, DmaExtent extent) {
  const uint32_t g = sdma_linear_granularity(micro, bpe);
  if (g == 0 || extent.width == 0 || extent.height == 0 || extent.depth == 0 || linear.slice_pitch >= kGfx6SlicePitchLimit ||
      linear_at.y >= kGfx6CoordLimit || linear_at.z >= kGfx6CoordLimit ||
      extent.height > kGfx6CoordLimit || extent.depth > kGfx6CoordLimit || extent.width > kGfx6CoordLimit) [[unlikely]] {
    return {};
  }
  const uint32_t lead = tiled_x % g;
  const uint64_t start = uint64_t{linear_at.z} * linear.slice_pitch + uint64_t{linear_at.y} * linear.pitch + linear_at.x;
  if (start < lead) [[unlikely]] return {};
  const uint64_t row_span = (uint64_t{lead} + extent.width + g - 1) / g * g;
  const uint64_t last_row = (uint64_t{linear_at.z} + extent.depth - 1) * linear.slice_pitch +
                            (uint64_t{linear_at.y} + extent.height - 1) * linear.pitch + linear_at.x - lead;
  DmaByteRange r;
  r.first = linear.address + (start - lead) * bpe;
  r.end = linear.address + (last_row + row_span) * bpe;
  return r;
}

void dma_copy_linear_subwindow(AmdSiDmaWriter& writer, Chip chip, uint32_t bytes_per_element, const DmaLinearSurface& dst,
                               DmaPoint dst_at, const DmaLinearSurface& src, DmaPoint src_at, DmaExtent extent) {
  if (chip >= Chip::Count || chip_generation(chip) != writer.generation() || !valid_element_size(bytes_per_element)) [[unlikely]] {
    writer.refuse();
    return;
  }
  if (writer.generation() == Generation::Gfx6) {
    gfx6_linear(writer, bytes_per_element, dst, dst_at, src, src_at, extent);
  } else {
    gfx7_linear(writer, chip, bytes_per_element, dst, dst_at, src, src_at, extent);
  }
}

void dma_copy_tiled_subwindow(AmdSiDmaWriter& writer, Chip chip, uint32_t bytes_per_element, DmaTiledDirection direction,
                              const DmaTiledSurface& tiled, DmaPoint tiled_at, const DmaLinearSurface& linear, DmaPoint linear_at,
                              DmaExtent extent) {
  if (chip >= Chip::Count || chip_generation(chip) != writer.generation() || !valid_element_size(bytes_per_element)) [[unlikely]] {
    writer.refuse();
    return;
  }
  if (writer.generation() == Generation::Gfx6) {
    gfx6_tiled(writer, bytes_per_element, direction, tiled, tiled_at, linear, linear_at, extent);
  } else {
    gfx7_tiled(writer, chip, bytes_per_element, direction, tiled, tiled_at, linear, linear_at, extent);
  }
}

void dma_copy_tiled_to_tiled(AmdSiDmaWriter& writer, Chip chip, uint32_t bytes_per_element, const DmaTiledSurface& dst, DmaPoint dst_at,
                             const DmaTiledSurface& src, DmaPoint src_at, DmaExtent extent) {
  if (chip >= Chip::Count || chip_generation(chip) != writer.generation() || !valid_element_size(bytes_per_element)) [[unlikely]] {
    writer.refuse();
    return;
  }
  if (writer.generation() == Generation::Gfx6) {
    gfx6_tiled_to_tiled(writer, bytes_per_element, dst, dst_at, src, src_at, extent);
  } else {
    gfx7_tiled_to_tiled(writer, chip, bytes_per_element, dst, dst_at, src, src_at, extent);
  }
}

}  // namespace hardware::amd_si
