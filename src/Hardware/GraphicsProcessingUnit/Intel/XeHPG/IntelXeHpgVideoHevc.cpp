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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoHevc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVideoCommandTables.hpp"

namespace hardware::intel_xehpg {

using intel_mem::IntelMemCommandWriter;

namespace {

// The up-right diagonal scan of H.265 6.5.3 for a square block, as raster positions.
template <uint32_t N>
struct DiagScan {
  uint8_t pos[N * N] = {};
  constexpr DiagScan() {
    uint32_t i = 0;
    int32_t x = 0, y = 0;
    while (i < N * N) {
      while (y >= 0) {
        if (x < static_cast<int32_t>(N) && y < static_cast<int32_t>(N)) pos[i++] = static_cast<uint8_t>(y * static_cast<int32_t>(N) + x);
        --y;
        ++x;
      }
      y = x;
      x = 0;
    }
  }
};
constexpr DiagScan<4> kDiag4{};
constexpr DiagScan<8> kDiag8{};
static_assert(kDiag4.pos[1] == 4 && kDiag4.pos[2] == 1 && kDiag4.pos[15] == 15, "H.265 6.5.3 4x4 up-right diagonal scan");
static_assert(kDiag8.pos[1] == 8 && kDiag8.pos[2] == 1 && kDiag8.pos[3] == 16 && kDiag8.pos[63] == 63, "8x8 up-right diagonal scan");

}  // namespace

const uint8_t kHevcDiag4x4[16] = {kDiag4.pos[0],  kDiag4.pos[1],  kDiag4.pos[2],  kDiag4.pos[3],  kDiag4.pos[4],  kDiag4.pos[5],
                                  kDiag4.pos[6],  kDiag4.pos[7],  kDiag4.pos[8],  kDiag4.pos[9],  kDiag4.pos[10], kDiag4.pos[11],
                                  kDiag4.pos[12], kDiag4.pos[13], kDiag4.pos[14], kDiag4.pos[15]};
const uint8_t kHevcDiag8x8[64] = {
    kDiag8.pos[0],  kDiag8.pos[1],  kDiag8.pos[2],  kDiag8.pos[3],  kDiag8.pos[4],  kDiag8.pos[5],  kDiag8.pos[6],  kDiag8.pos[7],
    kDiag8.pos[8],  kDiag8.pos[9],  kDiag8.pos[10], kDiag8.pos[11], kDiag8.pos[12], kDiag8.pos[13], kDiag8.pos[14], kDiag8.pos[15],
    kDiag8.pos[16], kDiag8.pos[17], kDiag8.pos[18], kDiag8.pos[19], kDiag8.pos[20], kDiag8.pos[21], kDiag8.pos[22], kDiag8.pos[23],
    kDiag8.pos[24], kDiag8.pos[25], kDiag8.pos[26], kDiag8.pos[27], kDiag8.pos[28], kDiag8.pos[29], kDiag8.pos[30], kDiag8.pos[31],
    kDiag8.pos[32], kDiag8.pos[33], kDiag8.pos[34], kDiag8.pos[35], kDiag8.pos[36], kDiag8.pos[37], kDiag8.pos[38], kDiag8.pos[39],
    kDiag8.pos[40], kDiag8.pos[41], kDiag8.pos[42], kDiag8.pos[43], kDiag8.pos[44], kDiag8.pos[45], kDiag8.pos[46], kDiag8.pos[47],
    kDiag8.pos[48], kDiag8.pos[49], kDiag8.pos[50], kDiag8.pos[51], kDiag8.pos[52], kDiag8.pos[53], kDiag8.pos[54], kDiag8.pos[55],
    kDiag8.pos[56], kDiag8.pos[57], kDiag8.pos[58], kDiag8.pos[59], kDiag8.pos[60], kDiag8.pos[61], kDiag8.pos[62], kDiag8.pos[63],
};

namespace {

namespace mat = st::memoryaddressattributes;
constexpr uint64_t kAddressLimit = 1ull << 48;
constexpr uint64_t kPage = 4096;
constexpr uint32_t kBsdOffsetLimit = 1u << 29;   // HCP_BSD_OBJECT Indirect BSD Data Start Address: bits 28:0
constexpr uint32_t kSurfaceIdDecoded = 0, kSurfaceIdReference = 5;
constexpr uint32_t kTrModeTileF = 3;              // MEMORYADDRESSATTRIBUTES Tiled Resource Mode TRMODE_TILEF (Tile4)
constexpr uint8_t kSliceB = 0, kSliceP = 1, kSliceI = 2;
constexpr uint32_t kRefIdxDwords = vcmd::hcp_ref_idx_state::kDwords;
constexpr uint32_t kWeightDwords = vcmd::hcp_weightoffset_state::kDwords;
constexpr uint32_t kQmDwords = vcmd::hcp_qm_state::kDwords;

static_assert(kHevcPictureDwords == 2 * vcmd::hcp_surface_state::kDwords + vcmd::hcp_pipe_buf_addr_state::kDwords +
                                        vcmd::hcp_ind_obj_base_addr_state::kDwords + kHevcQmCommands * kQmDwords +
                                        vcmd::hcp_pic_state::kDwords,
              "the picture commands' length");
static_assert(kHevcTileStateDwords == vcmd::hcp_tile_state::kDwords, "HCP_TILE_STATE length");
static_assert(vcmd::hcp_slice_state::kDwords == 13 && vcmd::hcp_ref_idx_state::kDwords == 18 &&
              vcmd::hcp_weightoffset_state::kDwords == 42 && vcmd::hcp_bsd_object::kDwords == 3, "HCP slice command lengths");
static_assert(vcmd::hcp_tile_state::element0::kCount == 5 && vcmd::hcp_tile_state::element1::kCount == 6 &&
              st::hcp_tile_position_in_ctb_msb::element::kCount == 22, "HCP_TILE_STATE positions");

// What the SPS and PPS give the rest of the encoders, after the checks.
struct Derived {
  uint32_t min_cb_log2 = 0, ctb_log2 = 0, min_tb_log2 = 0, max_tb_log2 = 0;
  uint32_t width_ctb = 0, height_ctb = 0, ctbs = 0;
  uint32_t bit_depth_y = 8, bit_depth_c = 8;
  uint32_t columns = 1, rows = 1;
  uint32_t col_bounds[kHevcMaxTileColumns + 1] = {};
  uint32_t row_bounds[kHevcMaxTileRows + 1] = {};
};

bool in_range(int32_t v, int32_t lo, int32_t hi) { return v >= lo && v <= hi; }
bool address_ok(uint64_t a) { return a != 0 && (a & 63) == 0 && a < kAddressLimit; }
bool buffer_ok(const VideoBuffer& b, uint64_t needed) {
  return address_ok(b.address) && b.bytes >= needed && b.bytes <= kAddressLimit - b.address;
}
uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

bool bounds_of(const HevcPictureParams& p, uint32_t pic_ctbs, bool columns, uint32_t* bounds, uint32_t* count) {
  const uint32_t n = (columns ? p.num_tile_columns_minus1 : p.num_tile_rows_minus1) + 1u;
  const uint32_t limit = columns ? kHevcMaxTileColumns : kHevcMaxTileRows;
  if (!p.tiles) {
    bounds[0] = 0;
    bounds[1] = pic_ctbs;
    *count = 1;
    return true;
  }
  if (n > limit || n > pic_ctbs) [[unlikely]] return false;
  bounds[0] = 0;
  if (p.uniform_spacing) {
    // 6-3 / 6-4: ((i + 1) * PicWidthInCtbsY) / n - (i * PicWidthInCtbsY) / n; the boundaries themselves are (i * size) / n.
    for (uint32_t i = 1; i <= n; ++i) bounds[i] = (i * pic_ctbs) / n;
  } else {
    const uint16_t* sizes = columns ? p.column_width_minus1 : p.row_height_minus1;
    uint32_t at = 0;
    for (uint32_t i = 0; i + 1 < n; ++i) {
      at += sizes[i] + 1u;
      if (at >= pic_ctbs) [[unlikely]] return false;   // the last tile keeps at least one CTB
      bounds[i + 1] = at;
    }
    bounds[n] = pic_ctbs;
  }
  *count = n;
  return true;
}

XeHpgStatus derive(const HevcPictureParams& p, Derived* d) {
  // Unsupported, not guessed (status file, Open gaps): the document has no HCP_PALETTE_INITIALIZER_STATE or SCC fields, no
  // extended-precision field, and no surface format or chroma setting for 4:0:0 or separate colour planes.
  if (p.chroma_format_idc == 0 || p.separate_colour_plane || p.extended_precision_processing || p.scc_extension) [[unlikely]]
    return XeHpgStatus::Unsupported;
  if (p.chroma_format_idc > 3 || p.bit_depth_luma_minus8 > 4 || p.bit_depth_chroma_minus8 > 4) [[unlikely]] return XeHpgStatus::BadArgument;
  d->min_cb_log2 = p.log2_min_luma_coding_block_size_minus3 + 3u;
  d->ctb_log2 = d->min_cb_log2 + p.log2_diff_max_min_luma_coding_block_size;
  d->min_tb_log2 = p.log2_min_luma_transform_block_size_minus2 + 2u;
  d->max_tb_log2 = d->min_tb_log2 + p.log2_diff_max_min_luma_transform_block_size;
  if (d->min_cb_log2 > 6 || d->ctb_log2 < 4 || d->ctb_log2 > 6) [[unlikely]] return XeHpgStatus::BadArgument;
  if (d->min_tb_log2 >= d->min_cb_log2 || d->max_tb_log2 > 5 || d->max_tb_log2 > d->ctb_log2) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.max_transform_hierarchy_depth_inter > d->ctb_log2 - d->min_tb_log2 ||
      p.max_transform_hierarchy_depth_intra > d->ctb_log2 - d->min_tb_log2) [[unlikely]]
    return XeHpgStatus::BadArgument;
  const uint32_t min_cb = 1u << d->min_cb_log2;
  if (p.width == 0 || p.height == 0 || p.width > kVideoMaxDimension || p.height > kVideoMaxDimension) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((p.width & (min_cb - 1)) != 0 || (p.height & (min_cb - 1)) != 0) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t ctb = 1u << d->ctb_log2;
  d->width_ctb = (p.width + ctb - 1) / ctb;
  d->height_ctb = (p.height + ctb - 1) / ctb;
  d->ctbs = d->width_ctb * d->height_ctb;
  d->bit_depth_y = 8u + p.bit_depth_luma_minus8;
  d->bit_depth_c = 8u + p.bit_depth_chroma_minus8;
  if (p.pcm) {
    const uint32_t lo = p.log2_min_pcm_luma_coding_block_size_minus3 + 3u, hi = lo + p.log2_diff_max_min_pcm_luma_coding_block_size;
    const uint32_t lo_min = d->min_cb_log2 < 5 ? d->min_cb_log2 : 5u, top = d->ctb_log2 < 5 ? d->ctb_log2 : 5u;
    if (lo < lo_min || hi > top) [[unlikely]] return XeHpgStatus::BadArgument;
    if (p.pcm_sample_bit_depth_luma_minus1 + 1u > d->bit_depth_y || p.pcm_sample_bit_depth_chroma_minus1 + 1u > d->bit_depth_c) [[unlikely]]
      return XeHpgStatus::BadArgument;
  }
  // PPS.
  if (p.diff_cu_qp_delta_depth > p.log2_diff_max_min_luma_coding_block_size) [[unlikely]] return XeHpgStatus::BadArgument;
  const int32_t qp_bd_offset_y = 6 * static_cast<int32_t>(p.bit_depth_luma_minus8);
  if (!in_range(p.init_qp_minus26, -(26 + qp_bd_offset_y), 25)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!in_range(p.pps_cb_qp_offset, -12, 12) || !in_range(p.pps_cr_qp_offset, -12, 12)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.log2_parallel_merge_level_minus2 + 2u > d->ctb_log2) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.tiles && p.num_tile_columns_minus1 == 0 && p.num_tile_rows_minus1 == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!bounds_of(p, d->width_ctb, true, d->col_bounds, &d->columns) || !bounds_of(p, d->height_ctb, false, d->row_bounds, &d->rows)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  // PPS range extension.
  if (p.log2_max_transform_skip_block_size_minus2 + 2u > 5u) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.chroma_qp_offset_list) {
    if (p.chroma_qp_offset_list_len_minus1 > 5 || p.diff_cu_chroma_qp_offset_depth > p.log2_diff_max_min_luma_coding_block_size) [[unlikely]]
      return XeHpgStatus::BadArgument;
    for (uint32_t i = 0; i <= p.chroma_qp_offset_list_len_minus1; ++i)
      if (!in_range(p.cb_qp_offset_list[i], -12, 12) || !in_range(p.cr_qp_offset_list[i], -12, 12)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  const uint32_t sao_y = d->bit_depth_y > 10 ? d->bit_depth_y - 10 : 0u, sao_c = d->bit_depth_c > 10 ? d->bit_depth_c - 10 : 0u;
  if (p.log2_sao_offset_scale_luma > sao_y || p.log2_sao_offset_scale_chroma > sao_c) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.bottom_field && !p.field_pic) [[unlikely]] return XeHpgStatus::BadArgument;
  if (p.scaling_list) {
    for (const auto& l : p.scaling.list4x4)
      for (const uint8_t v : l)
        if (v == 0) [[unlikely]] return XeHpgStatus::BadArgument;
    for (const auto& l : p.scaling.list8x8)
      for (const uint8_t v : l)
        if (v == 0) [[unlikely]] return XeHpgStatus::BadArgument;
    for (const auto& l : p.scaling.list16x16)
      for (const uint8_t v : l)
        if (v == 0) [[unlikely]] return XeHpgStatus::BadArgument;
    for (const auto& l : p.scaling.list32x32)
      for (const uint8_t v : l)
        if (v == 0) [[unlikely]] return XeHpgStatus::BadArgument;
    for (const uint8_t v : p.scaling.dc16x16)
      if (v == 0) [[unlikely]] return XeHpgStatus::BadArgument;
    for (const uint8_t v : p.scaling.dc32x32)
      if (v == 0) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

HevcSurfaceFormat format_of(const HevcPictureParams& p) {
  const uint32_t depth = 8u + (p.bit_depth_luma_minus8 > p.bit_depth_chroma_minus8 ? p.bit_depth_luma_minus8 : p.bit_depth_chroma_minus8);
  const uint32_t band = depth <= 8 ? 0u : (depth <= 10 ? 1u : 2u);
  constexpr HevcSurfaceFormat kTable[3][3] = {
      {HevcSurfaceFormat::Planar420_8, HevcSurfaceFormat::P010, HevcSurfaceFormat::P016},   // 4:2:0
      {HevcSurfaceFormat::Yuy2, HevcSurfaceFormat::Y210, HevcSurfaceFormat::Y210},          // 4:2:2 (Y216 / Y210 share the code)
      {HevcSurfaceFormat::Ayuv, HevcSurfaceFormat::Y410, HevcSurfaceFormat::Y416},          // 4:4:4
  };
  return kTable[p.chroma_format_idc - 1u][band];
}
// Bytes per pixel of the (first) plane.
uint32_t pixel_bytes(HevcSurfaceFormat f) {
  switch (f) {
    case HevcSurfaceFormat::Planar420_8: return 1;
    case HevcSurfaceFormat::P010:
    case HevcSurfaceFormat::P016:
    case HevcSurfaceFormat::Yuy2: return 2;
    case HevcSurfaceFormat::Y210:
    case HevcSurfaceFormat::Ayuv:
    case HevcSurfaceFormat::Y410: return 4;
    case HevcSurfaceFormat::Y416: return 8;
  }
  return 8;
}
bool planar(HevcSurfaceFormat f) {
  return f == HevcSurfaceFormat::Planar420_8 || f == HevcSurfaceFormat::P010 || f == HevcSurfaceFormat::P016;
}

XeHpgStatus target_valid(const HevcPictureParams& p, const Derived& d, const HevcDecodeTarget& t) {
  const HevcSurfaceFormat format = format_of(p);
  const HevcSurface& s = t.output;
  if (!address_ok(s.address) || t.mocs > 127) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.pitch == 0 || s.pitch > (1u << 17) || s.pitch < uint32_t{p.width} * pixel_bytes(format)) [[unlikely]] return XeHpgStatus::BadArgument;
  uint64_t rows = p.height;
  if (planar(format)) {
    const uint32_t min_cb = 1u << d.min_cb_log2;
    if (s.uv_row < p.height || (s.uv_row & (min_cb - 1)) != 0 || s.uv_row >= (1u << 15)) [[unlikely]] return XeHpgStatus::BadArgument;
    rows = uint64_t{s.uv_row} + (p.height + 1u) / 2u;
  } else if (s.uv_row != 0) [[unlikely]] {
    return XeHpgStatus::BadArgument;   // the packed 4:2:2 / 4:4:4 formats have one plane
  }
  if (uint64_t{s.pitch} * rows > kAddressLimit - s.address) [[unlikely]] return XeHpgStatus::BadArgument;

  HevcBufferParams bp;
  bp.width = p.width;
  bp.height = p.height;
  bp.log2_ctb = static_cast<uint8_t>(d.ctb_log2);
  bp.bit_depth = static_cast<uint8_t>(d.bit_depth_y > d.bit_depth_c ? d.bit_depth_y : d.bit_depth_c);
  bp.chroma = static_cast<ChromaFormat>(p.chroma_format_idc);
  struct Need { HevcBuffer kind; const VideoBuffer* buffer; };
  const Need needs[] = {
      {HevcBuffer::MvTemporal, &t.mv_buffer},
      {HevcBuffer::DeblockingLine, &t.deblocking_line},
      {HevcBuffer::DeblockingTileLine, &t.deblocking_tile_line},
      {HevcBuffer::DeblockingTileColumn, &t.deblocking_tile_column},
      {HevcBuffer::MetadataLine, &t.metadata_line},
      {HevcBuffer::MetadataTileLine, &t.metadata_tile_line},
      {HevcBuffer::MetadataTileColumn, &t.metadata_tile_column},
      {HevcBuffer::SaoLine, &t.sao_line},
      {HevcBuffer::SaoTileLine, &t.sao_tile_line},
      {HevcBuffer::SaoTileColumn, &t.sao_tile_column},
      {HevcBuffer::MvUpRightColumn, &t.mv_up_right_column},
      {HevcBuffer::IntraUpRightColumn, &t.intra_up_right_column},
      {HevcBuffer::IntraLeftReconColumn, &t.intra_left_recon_column},
  };
  for (const Need& n : needs) {
    uint64_t bytes = 0;
    const XeHpgStatus st = hevc_buffer_size(n.kind, bp, &bytes);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    if (!buffer_ok(*n.buffer, bytes)) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  // The bitstream: any byte alignment; the command takes its 4 KiB page and an upper bound rounded up to 4 KiB.
  if (t.bitstream.address == 0 || t.bitstream.bytes == 0 || t.bitstream.address >= kAddressLimit ||
      t.bitstream.bytes > kAddressLimit - t.bitstream.address ||
      align_up(t.bitstream.address + t.bitstream.bytes, kPage) > kAddressLimit) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if ((t.bitstream.address & (kPage - 1)) + t.bitstream.bytes > kBsdOffsetLimit) [[unlikely]] return XeHpgStatus::BadArgument;
  return XeHpgStatus::Ok;
}

XeHpgStatus refs_valid(ArrayView<const HevcReference> refs, const HevcDecodeTarget& t) {
  if (refs.size() != kHevcRefSlots) [[unlikely]] return XeHpgStatus::BadArgument;
  for (const HevcReference& r : refs) {
    if (!r.present) continue;
    if (!address_ok(r.surface) || !address_ok(r.mv_buffer)) [[unlikely]] return XeHpgStatus::BadArgument;
    if (r.surface == t.output.address || r.mv_buffer == t.mv_buffer.address) [[unlikely]] return XeHpgStatus::BadArgument;
    if (r.bottom_field && !r.field_pic) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  return XeHpgStatus::Ok;
}

void set_attributes(XeHpgFields& f, uint16_t dword, uint8_t mocs, bool tiled) {
  f.set(mat::kMocs.at(dword), mocs);
  if (tiled) f.set(mat::kTiledResourceMode.at(dword), kTrModeTileF);
}
Field element_field(uint32_t start_bit, uint32_t element_bits, uint32_t index, uint8_t lo, uint8_t width) {
  const uint32_t bit = start_bit + index * element_bits;
  return Field{static_cast<uint16_t>(bit / 32), static_cast<uint8_t>(bit % 32 + lo), width, FieldKind::Value};
}

// --- Slices.

uint32_t list_count(uint8_t type) { return type == kSliceB ? 2u : (type == kSliceP ? 1u : 0u); }
bool weighted(const HevcPictureParams& p, uint8_t type) {
  return (type == kSliceP && p.weighted_pred) || (type == kSliceB && p.weighted_bipred);
}
uint32_t tile_index(const uint32_t* bounds, uint32_t count, uint32_t at) {
  uint32_t i = 0;
  while (i + 1 < count && at >= bounds[i + 1]) ++i;
  return i;
}
// The CTB's address in tile scan (6.5.1, without the tables).
uint32_t tile_scan(const Derived& d, uint32_t rs) {
  const uint32_t x = rs % d.width_ctb, y = rs / d.width_ctb;
  const uint32_t tx = tile_index(d.col_bounds, d.columns, x), ty = tile_index(d.row_bounds, d.rows, y);
  const uint32_t tile_height = d.row_bounds[ty + 1] - d.row_bounds[ty], tile_width = d.col_bounds[tx + 1] - d.col_bounds[tx];
  return d.row_bounds[ty] * d.width_ctb + d.col_bounds[tx] * tile_height + (y - d.row_bounds[ty]) * tile_width + (x - d.col_bounds[tx]);
}
uint32_t tile_linear(const Derived& d, uint32_t rs) {
  const uint32_t x = rs % d.width_ctb, y = rs / d.width_ctb;
  return tile_index(d.row_bounds, d.rows, y) * d.columns + tile_index(d.col_bounds, d.columns, x);
}
uint32_t tile_start(const Derived& d, uint32_t tile) {
  const uint32_t tx = tile % d.columns, ty = tile / d.columns;
  return d.row_bounds[ty] * d.width_ctb + d.col_bounds[tx];
}
uint32_t tile_rows(const Derived& d, uint32_t tile) {
  const uint32_t ty = tile / d.columns;
  return d.row_bounds[ty + 1] - d.row_bounds[ty];
}

int32_t chroma_offset_of(const HevcPictureParams& p, const HevcSliceParams& s, uint32_t l, uint32_t i, uint32_t c) {
  const uint32_t depth_c = 8u + p.bit_depth_chroma_minus8;
  const int32_t half = 1 << (p.high_precision_offsets ? depth_c - 1 : 7u);
  const int32_t denom = static_cast<int32_t>(s.luma_log2_weight_denom) + s.delta_chroma_log2_weight_denom;
  const int32_t weight = (1 << denom) + s.delta_chroma_weight[l][i][c];
  const int32_t v = half - ((half * weight) >> denom) + s.delta_chroma_offset[l][i][c];
  return v < -half ? -half : (v > half - 1 ? half - 1 : v);
}

XeHpgStatus slice_valid(const HevcPictureParams& p, const Derived& d, ArrayView<const HevcReference> refs, const HevcDecodeTarget& t,
                        const HevcSliceParams& s) {
  if (s.slice_type > kSliceI) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.slice_segment_address >= d.ctbs) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.data_bytes == 0 || s.data_offset > t.bitstream.bytes || s.data_bytes > t.bitstream.bytes - s.data_offset) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (uint32_t{s.header_bytes} + s.header_emulation_bytes >= s.data_bytes) [[unlikely]] return XeHpgStatus::BadArgument;
  const int32_t qp_bd_offset_y = 6 * static_cast<int32_t>(p.bit_depth_luma_minus8);
  if (!in_range(26 + p.init_qp_minus26 + s.slice_qp_delta, -qp_bd_offset_y, 51)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!in_range(s.slice_cb_qp_offset, -12, 12) || !in_range(s.slice_cr_qp_offset, -12, 12) ||
      !in_range(p.pps_cb_qp_offset + s.slice_cb_qp_offset, -12, 12) || !in_range(p.pps_cr_qp_offset + s.slice_cr_qp_offset, -12, 12)) [[unlikely]]
    return XeHpgStatus::BadArgument;
  if (s.cu_chroma_qp_offset && !p.chroma_qp_offset_list) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!in_range(s.beta_offset_div2, -6, 6) || !in_range(s.tc_offset_div2, -6, 6)) [[unlikely]] return XeHpgStatus::BadArgument;
  if (s.five_minus_max_num_merge_cand > 4) [[unlikely]] return XeHpgStatus::BadArgument;
  if ((s.sao_luma || s.sao_chroma) && !p.sample_adaptive_offset) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t lists = list_count(s.slice_type);
  const uint32_t counts[2] = {s.num_ref_idx_l0_active_minus1 + 1u, s.num_ref_idx_l1_active_minus1 + 1u};
  for (uint32_t l = 0; l < lists; ++l) {
    if (counts[l] > kHevcListEntries) [[unlikely]] return XeHpgStatus::BadArgument;
    for (uint32_t i = 0; i < counts[l]; ++i)
      if (s.ref_list[l][i] >= kHevcRefSlots || !refs[s.ref_list[l][i]].present) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  if (s.temporal_mvp && lists != 0) {
    const uint32_t l = (s.slice_type == kSliceP || s.collocated_from_l0) ? 0u : 1u;
    if (s.collocated_ref_idx >= counts[l]) [[unlikely]] return XeHpgStatus::BadArgument;
  }
  if (weighted(p, s.slice_type)) {
    const int32_t chroma_denom = static_cast<int32_t>(s.luma_log2_weight_denom) + s.delta_chroma_log2_weight_denom;
    if (s.luma_log2_weight_denom > 7 || !in_range(chroma_denom, 0, 7)) [[unlikely]] return XeHpgStatus::BadArgument;
    const int32_t luma_half = p.high_precision_offsets ? 1 << (7u + p.bit_depth_luma_minus8) : 128;
    const int32_t chroma_half = p.high_precision_offsets ? 1 << (7u + p.bit_depth_chroma_minus8) : 128;
    for (uint32_t l = 0; l < lists; ++l) {
      for (uint32_t i = 0; i < counts[l]; ++i) {
        if (!in_range(s.delta_luma_weight[l][i], -128, 127) || !in_range(s.luma_offset[l][i], -luma_half, luma_half - 1)) [[unlikely]]
          return XeHpgStatus::BadArgument;
        for (uint32_t c = 0; c < 2; ++c)
          if (!in_range(s.delta_chroma_weight[l][i][c], -128, 127) ||
              !in_range(s.delta_chroma_offset[l][i][c], -4 * chroma_half, 4 * chroma_half - 1)) [[unlikely]]
            return XeHpgStatus::BadArgument;
      }
    }
  }
  return XeHpgStatus::Ok;
}

// One HCP_SLICE_STATE / HCP_BSD_OBJECT pair: a slice segment, or its part in one tile.
struct Piece {
  uint32_t start = 0;            // raster CTB address
  uint32_t next = 0;             // the next piece's start (unused when last)
  bool last = false;             // the picture's last
  bool last_of_tile = false;
  bool last_of_tile_column = false;
  bool split = false;            // not the segment's first tile
  uint32_t header_bytes = 0;
  uint32_t bsd_offset = 0;       // from the HCP bitstream base
  uint32_t bsd_bytes = 0;
};

struct Collocated {
  bool valid = false;            // a P / B slice with TMVP came first: later I or non-TMVP slices repeat its choice
  uint32_t index = 0;
  bool from_l0 = false;
};

bool encode_slice_state(const HevcPictureParams& p, const Derived& d, ArrayView<const HevcReference> refs, const HevcSliceParams& s,
                        uint32_t original_start, const Collocated& col, const Piece& piece, XeHpgPacket<vcmd::hcp_slice_state::kDwords>& cmd) {
  namespace ss = vcmd::hcp_slice_state;
  cmd.set(ss::kSliceHorizontalPosition, piece.start % d.width_ctb);
  cmd.set(ss::kSliceVerticalPosition, piece.start / d.width_ctb);
  cmd.set(ss::kNextSliceHorizontalPosition, piece.last ? 0u : piece.next % d.width_ctb);
  cmd.set(ss::kNextSliceVerticalPosition, piece.last ? 0u : piece.next / d.width_ctb);
  cmd.set(ss::kSliceType, s.slice_type);
  cmd.flag(ss::kLastSlice, piece.last);
  const int32_t qp = 26 + p.init_qp_minus26 + s.slice_qp_delta;
  cmd.flag(ss::kSliceQpSign, qp < 0);
  cmd.set(ss::kSliceQp, static_cast<uint32_t>(qp < 0 ? -qp : qp));
  cmd.flag(ss::kDependentSlice, s.dependent_slice_segment);
  cmd.flag(ss::kSliceTemporalMvpEnable, s.temporal_mvp);
  cmd.set_signed(ss::kSliceCbQpOffset, s.slice_cb_qp_offset);
  cmd.set_signed(ss::kSliceCrQpOffset, s.slice_cr_qp_offset);
  cmd.flag(ss::kCuChromaQpOffsetEnable, s.cu_chroma_qp_offset);
  cmd.flag(ss::kLastSliceOfTile, piece.last_of_tile);
  cmd.flag(Field{3, kHcpSliceLastSliceOfTileColumnBit, 1, FieldKind::Value}, piece.last_of_tile_column);
  cmd.flag(ss::kSliceHeaderDisableDeblockingFilter, s.deblocking_filter_disabled);
  cmd.set_signed(ss::kSliceTcOffsetDiv2, s.tc_offset_div2);
  cmd.set_signed(ss::kSliceBetaOffsetDiv2, s.beta_offset_div2);
  cmd.flag(ss::kSliceLoopFilterEnable, s.loop_filter_across_slices);
  cmd.flag(ss::kSliceSaoChroma, s.sao_chroma);
  cmd.flag(ss::kSliceSaoLuma, s.sao_luma);
  cmd.flag(ss::kMvdL1Zero, s.mvd_l1_zero);
  // Low delay: no reference of either list follows the current picture in output order.
  bool low_delay = s.slice_type != kSliceI;
  const uint32_t counts[2] = {s.num_ref_idx_l0_active_minus1 + 1u, s.num_ref_idx_l1_active_minus1 + 1u};
  for (uint32_t l = 0; l < list_count(s.slice_type); ++l)
    for (uint32_t i = 0; i < counts[l]; ++i) low_delay = low_delay && refs[s.ref_list[l][i]].poc <= p.poc;
  cmd.flag(ss::kLowDelay, low_delay);
  cmd.flag(ss::kCollocatedFromL0, col.from_l0);
  cmd.set(ss::kCollocatedMvTemporalBufferIndex, col.index);
  const bool weights = weighted(p, s.slice_type);
  cmd.set(ss::kLog2WeightDenominatorLuma, weights ? s.luma_log2_weight_denom : 0u);
  cmd.set(ss::kLog2WeightDenominatorChroma,
          weights ? static_cast<uint32_t>(static_cast<int32_t>(s.luma_log2_weight_denom) + s.delta_chroma_log2_weight_denom) : 0u);
  cmd.flag(ss::kCabacInit, s.cabac_init);
  cmd.set(ss::kMaxMergeIndex, 4u - s.five_minus_max_num_merge_cand);
  cmd.set(ss::kSliceHeaderLength, piece.header_bytes);
  cmd.flag(Field{7, kHcpSliceDependentDueToTileSplitBit, 1, FieldKind::Value}, piece.split);
  cmd.set(ss::kOriginalSliceStartCtbX, original_start % d.width_ctb);
  cmd.set(ss::kOriginalSliceStartCtbY, original_start / d.width_ctb);
  return cmd.ok();
}

bool encode_ref_idx(const HevcPictureParams& p, ArrayView<const HevcReference> refs, const HevcSliceParams& s, uint32_t list,
                    XeHpgPacket<kRefIdxDwords>& cmd) {
  namespace ri = vcmd::hcp_ref_idx_state;
  namespace re = st::hcp_ref_list_entry;
  const uint32_t count = (list == 0 ? s.num_ref_idx_l0_active_minus1 : s.num_ref_idx_l1_active_minus1) + 1u;
  cmd.set(ri::kReferencePictureListSelect, list);
  cmd.set(ri::kNumberOfReferenceIndexesActive, count - 1u);
  for (uint32_t i = 0; i < count; ++i) {
    const uint16_t at = static_cast<uint16_t>(ri::element::kStartBit / 32 + i);
    const HevcReference& r = refs[s.ref_list[list][i]];
    const int32_t diff = p.poc - r.poc;
    const int32_t tb = diff < -128 ? -128 : (diff > 127 ? 127 : diff);
    cmd.set_at(at, re::kReferencePictureTbValue, static_cast<uint8_t>(tb));
    cmd.set_at(at, re::kListEntry, s.ref_list[list][i]);
    // Luma / Chroma Weighted Prediction stay 0 (Default): both reference implementations write it so in decode, the weights are in
    // HCP_WEIGHTOFFSET_STATE.
    cmd.set_at(at, re::kLongTermReference, r.long_term ? 1u : 0u);
    cmd.set_at(at, re::kFieldPic, r.field_pic ? 1u : 0u);
    cmd.set_at(at, re::kTopField, r.bottom_field ? 0u : 1u);
  }
  return cmd.ok();
}

bool encode_weights(const HevcPictureParams& p, const HevcSliceParams& s, uint32_t list, XeHpgPacket<kWeightDwords>& cmd) {
  namespace wo = vcmd::hcp_weightoffset_state;
  namespace lu = st::hcp_weightoffset_luma_entry;
  namespace ch = st::hcp_weightoffset_chroma_entry;
  namespace cx = st::hcp_weightoffset_chroma_ext_entry;
  cmd.set(wo::kReferencePictureListSelect, list);
  const uint32_t count = (list == 0 ? s.num_ref_idx_l0_active_minus1 : s.num_ref_idx_l1_active_minus1) + 1u;
  for (uint32_t i = 0; i < count; ++i) {
    const uint16_t luma = static_cast<uint16_t>(wo::element0::kStartBit / 32 + i);
    const uint16_t chroma = static_cast<uint16_t>(wo::element1::kStartBit / 32 + i);
    const uint16_t ext = static_cast<uint16_t>(wo::element2::kStartBit / 32 + i / 2);
    const uint32_t offset = static_cast<uint16_t>(s.luma_offset[list][i]);
    cmd.set_at(luma, lu::kDeltaLumaWeightLx, static_cast<uint8_t>(s.delta_luma_weight[list][i]));
    cmd.set_at(luma, lu::kLumaOffsetLx, offset & 0xffu);
    cmd.set_at(luma, lu::kLumaOffsetLxMsbyte, (offset >> 8) & 0xffu);
    const uint32_t cb = static_cast<uint16_t>(chroma_offset_of(p, s, list, i, 0));
    const uint32_t cr = static_cast<uint16_t>(chroma_offset_of(p, s, list, i, 1));
    cmd.set_at(chroma, ch::kDeltaChromaWeightLx0, static_cast<uint8_t>(s.delta_chroma_weight[list][i][0]));
    cmd.set_at(chroma, ch::kChromaOffsetLx0, cb & 0xffu);
    cmd.set_at(chroma, ch::kDeltaChromaWeightLx1, static_cast<uint8_t>(s.delta_chroma_weight[list][i][1]));
    cmd.set_at(chroma, ch::kChromaOffsetLx1, cr & 0xffu);
    const bool odd = (i & 1u) != 0;
    cmd.set_at(ext, odd ? cx::kChromaOffsetLx0MsbyteI1 : cx::kChromaOffsetLx0MsbyteI, (cb >> 8) & 0xffu);
    cmd.set_at(ext, odd ? cx::kChromaOffsetLx1MsbyteI1 : cx::kChromaOffsetLx1MsbyteI, (cr >> 8) & 0xffu);
  }
  return cmd.ok();
}

// Walks the slice segments, calling `sink` with every command in order; the first failure ends the walk.
template <typename Sink>
XeHpgStatus walk_slices(const HevcPictureParams& p, const Derived& d, ArrayView<const HevcReference> refs, const HevcDecodeTarget& t,
                        ArrayView<const HevcSliceParams> slices, Sink&& sink) {
  if (slices.empty()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (slices[0].slice_segment_address != 0 || slices[0].dependent_slice_segment) [[unlikely]] return XeHpgStatus::BadArgument;
  const uint32_t base_delta = static_cast<uint32_t>(t.bitstream.address & (kPage - 1));
  const uint32_t tiles_total = d.columns * d.rows;
  Collocated col;
  uint32_t original_start = 0;
  for (uint32_t n = 0; n < slices.size(); ++n) {
    const HevcSliceParams& s = slices[n];
    XeHpgStatus st = slice_valid(p, d, refs, t, s);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    const bool last_slice = n + 1 == slices.size();
    if (!last_slice && tile_scan(d, slices[n + 1].slice_segment_address) <= tile_scan(d, s.slice_segment_address)) [[unlikely]]
      return XeHpgStatus::BadArgument;   // decoding order is increasing tile-scan order
    if (!s.dependent_slice_segment) original_start = s.slice_segment_address;

    // The collocated picture (HCP index = reference slot); later I / non-TMVP slices repeat the first inter TMVP slice's choice.
    Collocated use;
    if (s.temporal_mvp && s.slice_type != kSliceI) {
      const uint32_t l = (s.slice_type == kSliceP || s.collocated_from_l0) ? 0u : 1u;
      use = Collocated{true, s.ref_list[l][s.collocated_ref_idx], s.collocated_from_l0 || s.slice_type == kSliceP};
      if (!col.valid) col = use;
    } else if (col.valid) {
      use = col;
    } else {
      use.from_l0 = s.collocated_from_l0;
    }

    // The tiles the segment covers: 0 when the next segment starts in the same tile.
    const uint32_t first_tile = tile_linear(d, s.slice_segment_address);
    const uint32_t end_tile = last_slice ? tiles_total : tile_linear(d, slices[n + 1].slice_segment_address);
    const uint32_t tiles = end_tile - first_tile;
    if (tiles > 1) {
      // A segment over several tiles holds them whole (H.265 6.3.1): it starts and ends on tile boundaries.
      if (s.slice_segment_address != tile_start(d, first_tile) ||
          (!last_slice && slices[n + 1].slice_segment_address != tile_start(d, end_tile))) [[unlikely]]
        return XeHpgStatus::BadArgument;
      // Substreams: one per tile, or one per CTB row of each tile with wavefront parallel processing.
      uint64_t substreams = 0;
      for (uint32_t k = 0; k < tiles; ++k) substreams += p.entropy_coding_sync ? tile_rows(d, first_tile + k) : 1u;
      if (s.entry_point_offsets_minus1.size() + 1u != substreams) [[unlikely]] return XeHpgStatus::BadArgument;
    }
    const uint32_t pieces = tiles > 1 ? tiles : 1u;
    uint64_t consumed = 0;   // bytes of the NAL unit in earlier pieces
    uint64_t entry = 0;      // next entry point
    for (uint32_t k = 0; k < pieces; ++k) {
      Piece piece;
      const uint32_t tile = first_tile + k;
      piece.start = k == 0 ? s.slice_segment_address : tile_start(d, tile);
      const bool last_piece = k + 1 == pieces;
      piece.last = last_slice && last_piece;
      piece.next = last_piece ? (last_slice ? 0u : slices[n + 1].slice_segment_address) : tile_start(d, tile + 1);
      piece.last_of_tile = tiles >= 1;
      piece.last_of_tile_column = piece.last_of_tile && tile / d.columns == d.rows - 1;
      piece.split = k != 0;
      piece.header_bytes = k == 0 ? s.header_bytes : 0u;
      uint64_t bytes = 0;
      if (pieces == 1) {
        bytes = s.data_bytes;
      } else if (last_piece) {
        if (consumed >= s.data_bytes) [[unlikely]] return XeHpgStatus::BadArgument;
        bytes = s.data_bytes - consumed;
      } else {
        const uint32_t streams = p.entropy_coding_sync ? tile_rows(d, tile) : 1u;
        for (uint32_t j = 0; j < streams; ++j) bytes += uint64_t{s.entry_point_offsets_minus1[entry + j]} + 1u;
        entry += streams;
        if (k == 0) bytes += uint64_t{s.header_bytes} + s.header_emulation_bytes;
        if (bytes >= s.data_bytes - consumed) [[unlikely]] return XeHpgStatus::BadArgument;   // the later tiles keep data
      }
      piece.bsd_offset = static_cast<uint32_t>(base_delta + s.data_offset + consumed);
      piece.bsd_bytes = static_cast<uint32_t>(bytes);
      consumed += bytes;

      XeHpgPacket<vcmd::hcp_slice_state::kDwords> state(vcmd::hcp_slice_state::kHeader);
      if (!encode_slice_state(p, d, refs, s, original_start, use, piece, state)) [[unlikely]] return XeHpgStatus::BadArgument;
      st = sink(state.view());
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
      const uint32_t lists = list_count(s.slice_type);
      for (uint32_t l = 0; l < lists; ++l) {
        XeHpgPacket<kRefIdxDwords> ref(vcmd::hcp_ref_idx_state::kHeader);
        if (!encode_ref_idx(p, refs, s, l, ref)) [[unlikely]] return XeHpgStatus::BadArgument;
        st = sink(ref.view());
        if (st != XeHpgStatus::Ok) [[unlikely]] return st;
      }
      if (weighted(p, s.slice_type)) {
        for (uint32_t l = 0; l < lists; ++l) {
          XeHpgPacket<kWeightDwords> weights(vcmd::hcp_weightoffset_state::kHeader);
          if (!encode_weights(p, s, l, weights)) [[unlikely]] return XeHpgStatus::BadArgument;
          st = sink(weights.view());
          if (st != XeHpgStatus::Ok) [[unlikely]] return st;
        }
      }
      namespace bsd = vcmd::hcp_bsd_object;
      XeHpgPacket<bsd::kDwords> object(bsd::kHeader);
      object.set(bsd::kIndirectBsdDataLength, piece.bsd_bytes);
      object.set(bsd::kIndirectBsdDataStartAddress, piece.bsd_offset);
      if (!object.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
      st = sink(object.view());
      if (st != XeHpgStatus::Ok) [[unlikely]] return st;
    }
  }
  return XeHpgStatus::Ok;
}

XeHpgStatus check_all(const HevcPictureParams& p, ArrayView<const HevcReference> refs, const HevcDecodeTarget& t, Derived* d) {
  XeHpgStatus st = derive(p, d);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  st = target_valid(p, *d, t);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  return refs_valid(refs, t);
}

// The 20 HCP_QM_STATE of the picture into `out` (20 * 18 dwords): size, then intra / inter, then Y, Cb, Cr (32x32: Y only).
bool encode_qm(const HevcPictureParams& p, ArrayView<uint32_t> out) {
  namespace qm = vcmd::hcp_qm_state;
  uint32_t n = 0;
  bool ok = true;
  for (uint32_t size = 0; size < 4; ++size) {
    for (uint32_t pred = 0; pred < 2; ++pred) {
      for (uint32_t color = 0; color < 3; ++color) {
        if (size == 3 && color > 0) continue;
        ArrayView<uint32_t> cmd = out.subview(n * kQmDwords, kQmDwords);
        for (uint32_t& v : cmd) v = 0;
        cmd[0] = qm::kHeader;
        XeHpgFields f(cmd);
        f.set(qm::kPredictionType, pred);
        f.set(qm::kSizeid, size);
        f.set(qm::kColorComponent, color);
        const uint32_t id = 3 * pred + color;
        uint8_t matrix[64];
        uint32_t count = 64;
        uint32_t dc = 0;
        if (!p.scaling_list) {
          for (uint8_t& v : matrix) v = 16;
          count = size == 0 ? 16u : 64u;
          dc = size > 1 ? 16u : 0u;
        } else if (size == 0) {
          count = 16;
          for (uint32_t i = 0; i < 16; ++i) matrix[kHevcDiag4x4[i]] = p.scaling.list4x4[id][i];
        } else {
          const uint8_t* list = size == 1 ? p.scaling.list8x8[id] : (size == 2 ? p.scaling.list16x16[id] : p.scaling.list32x32[pred]);
          for (uint32_t i = 0; i < 64; ++i) matrix[kHevcDiag8x8[i]] = list[i];
          dc = size == 2 ? p.scaling.dc16x16[id] : (size == 3 ? p.scaling.dc32x32[pred] : 0u);
        }
        f.set(qm::kDcCoefficient, dc);
        for (uint32_t i = 0; i < count; ++i)
          f.set(element_field(qm::element::kStartBit, qm::element::kElementBits, i, 0, 8), matrix[i]);
        ok = ok && f.ok();
        ++n;
      }
    }
  }
  return ok && n == kHevcQmCommands;
}

}  // namespace

XeHpgStatus hevc_surface_format(const HevcPictureParams& p, HevcSurfaceFormat* out) {
  if (p.chroma_format_idc == 0 || p.separate_colour_plane) [[unlikely]] return XeHpgStatus::Unsupported;
  if (p.chroma_format_idc > 3 || p.bit_depth_luma_minus8 > 4 || p.bit_depth_chroma_minus8 > 4) [[unlikely]] return XeHpgStatus::BadArgument;
  *out = format_of(p);
  return XeHpgStatus::Ok;
}

int32_t hevc_chroma_offset(const HevcPictureParams& p, const HevcSliceParams& s, uint32_t list, uint32_t entry, uint32_t c) {
  if (list > 1 || entry >= kHevcListEntries || c > 1) return 0;
  return chroma_offset_of(p, s, list, entry, c);
}

bool hevc_tile_bounds(const HevcPictureParams& p, bool columns, uint32_t* bounds, uint32_t* count) {
  Derived d;
  if (derive(p, &d) != XeHpgStatus::Ok) [[unlikely]] return false;
  *count = columns ? d.columns : d.rows;
  for (uint32_t i = 0; i <= *count; ++i) bounds[i] = columns ? d.col_bounds[i] : d.row_bounds[i];
  return true;
}

XeHpgStatus encode_hevc_pipe_mode_select(ArrayView<uint32_t> out) {
  namespace pm = vcmd::hcp_pipe_mode_select;
  if (out.size() != pm::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  XeHpgPacket<pm::kDwords> cmd(pm::kHeader);
  cmd.set(pm::kCodecSelect, 0);            // decode
  cmd.set(pm::kCodecStandardSelect, 0);    // HEVC
  cmd.set(pm::kPipeWorkingMode, 0);        // legacy (one VDBOX)
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < pm::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_hevc_pic_state(const HevcPictureParams& p, ArrayView<uint32_t> out) {
  namespace ps = vcmd::hcp_pic_state;
  if (out.size() != ps::kDwords) [[unlikely]] return XeHpgStatus::BadArgument;
  Derived d;
  const XeHpgStatus st = derive(p, &d);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  XeHpgPacket<ps::kDwords> cmd(ps::kHeader);
  cmd.set(ps::kFrameWidthInMinimumCodingBlockSize, (p.width >> d.min_cb_log2) - 1u);
  cmd.set(ps::kFrameHeightInMinimumCodingBlockSize, (p.height >> d.min_cb_log2) - 1u);
  cmd.set(ps::kMinCuSize, d.min_cb_log2 - 3u);
  cmd.set(ps::kLcuSize, d.ctb_log2 - 3u);
  cmd.set(ps::kMinTuSize, d.min_tb_log2 - 2u);
  cmd.set(ps::kMaxTuSize, d.max_tb_log2 - 2u);
  // PCM sizes and depths: the SPS's, or with PCM off the largest size the field takes up to the CTB and 8-bit samples.
  if (p.pcm) {
    cmd.set(ps::kMinPcmSize, p.log2_min_pcm_luma_coding_block_size_minus3);
    cmd.set(ps::kMaxPcmSize, p.log2_min_pcm_luma_coding_block_size_minus3 + p.log2_diff_max_min_pcm_luma_coding_block_size);
    cmd.set(ps::kChromaPcmSampleBitDepth, p.pcm_sample_bit_depth_chroma_minus1);
    cmd.set(ps::kLumaPcmSampleBitDepth, p.pcm_sample_bit_depth_luma_minus1);
  } else {
    cmd.set(ps::kMinPcmSize, 0);
    cmd.set(ps::kMaxPcmSize, d.ctb_log2 - 3u < 2u ? d.ctb_log2 - 3u : 2u);
    cmd.set(ps::kChromaPcmSampleBitDepth, 7);
    cmd.set(ps::kLumaPcmSampleBitDepth, 7);
  }
  cmd.set(ps::kLog2SaoOffsetScaleLuma, p.log2_sao_offset_scale_luma);
  cmd.set(ps::kLog2SaoOffsetScaleChroma, p.log2_sao_offset_scale_chroma);
  cmd.flag(ps::kChromaQpOffsetListEnable, p.chroma_qp_offset_list);
  if (p.chroma_qp_offset_list) {
    cmd.set(ps::kChromaQpOffsetListLength, p.chroma_qp_offset_list_len_minus1);
    cmd.set(ps::kDiffCuChromaQpOffsetDepth, p.diff_cu_chroma_qp_offset_depth);
    const Field cb[6] = {ps::kCbQpOffsetList0, ps::kCbQpOffsetList1, ps::kCbQpOffsetList2,
                         ps::kCbQpOffsetList3, ps::kCbQpOffsetList4, ps::kCbQpOffsetList5};
    const Field cr[6] = {ps::kCrQpOffsetList0, ps::kCrQpOffsetList1, ps::kCrQpOffsetList2,
                         ps::kCrQpOffsetList3, ps::kCrQpOffsetList4, ps::kCrQpOffsetList5};
    for (uint32_t i = 0; i <= p.chroma_qp_offset_list_len_minus1; ++i) {
      cmd.set_signed(cb[i], p.cb_qp_offset_list[i]);
      cmd.set_signed(cr[i], p.cr_qp_offset_list[i]);
    }
  }
  cmd.set(ps::kChromaSubsampling, p.chroma_format_idc);
  // Collocated / Current Picture Is I Slice stay 0 in decode (both reference implementations).
  cmd.flag(ps::kHighPrecisionOffsetsEnable, p.high_precision_offsets);
  cmd.set(ps::kLog2MaxTransformSkipSize, p.log2_max_transform_skip_block_size_minus2 + 2u);
  cmd.flag(ps::kCrossComponentPredictionEnable, p.cross_component_prediction);
  cmd.flag(ps::kCabacBypassAlignmentEnable, p.cabac_bypass_alignment);
  cmd.flag(ps::kPersistentRiceAdaptationEnable, p.persistent_rice_adaptation);
  cmd.flag(ps::kIntraSmoothingDisable, p.intra_smoothing_disabled);
  cmd.flag(ps::kExplicitRdpcmEnable, p.explicit_rdpcm);
  cmd.flag(ps::kImplicitRdpcmEnable, p.implicit_rdpcm);
  cmd.flag(ps::kTransformSkipContextEnable, p.transform_skip_context);
  cmd.flag(ps::kTransformSkipRotationEnable, p.transform_skip_rotation);
  cmd.flag(ps::kSpsRangeExtensionEnable, p.sps_range_extension);
  cmd.flag(ps::kSampleAdaptiveOffsetEnable, p.sample_adaptive_offset);
  cmd.flag(ps::kPcmEnable, p.pcm);
  cmd.flag(ps::kCuQpDeltaEnable, p.cu_qp_delta);
  cmd.set(ps::kMaxDqpDepth, p.cu_qp_delta ? p.diff_cu_qp_delta_depth : 0u);
  cmd.flag(ps::kPcmLoopFilterDisable, p.pcm && p.pcm_loop_filter_disabled);
  cmd.flag(ps::kConstrainedIntraPrediction, p.constrained_intra_pred);
  cmd.set(ps::kLog2ParallelMergeLevel, p.log2_parallel_merge_level_minus2);
  cmd.flag(ps::kSignDataHiding, p.sign_data_hiding);
  cmd.flag(ps::kLoopFilterEnable, p.tiles ? p.loop_filter_across_tiles : true);   // loop_filter_across_tiles_enabled_flag (inferred 1)
  cmd.flag(ps::kEntropyCodingSyncEnable, p.entropy_coding_sync);
  cmd.flag(ps::kTilingEnable, p.tiles);
  cmd.flag(ps::kWeightedBipredicationEnable, p.weighted_bipred);
  cmd.flag(ps::kWeightedPredicationEnable, p.weighted_pred);
  cmd.flag(ps::kFieldPic, p.field_pic);
  cmd.flag(ps::kTopField, !p.bottom_field);
  cmd.flag(ps::kTransformSkipEnable, p.transform_skip);
  cmd.flag(ps::kAmpEnable, p.amp);
  cmd.flag(ps::kTransquantBypassEnable, p.transquant_bypass);
  cmd.flag(ps::kStrongIntraSmoothingEnable, p.strong_intra_smoothing);
  cmd.set_signed(ps::kPictureCbQpOffset, p.pps_cb_qp_offset);
  cmd.set_signed(ps::kPictureCrQpOffset, p.pps_cr_qp_offset);
  cmd.set(ps::kIntraMaxTransformHierarchyDepth, p.max_transform_hierarchy_depth_intra);
  cmd.set(ps::kInterMaxTransformHierarchyDepth, p.max_transform_hierarchy_depth_inter);
  cmd.set(ps::kChromaBitDepth, p.bit_depth_chroma_minus8);
  cmd.set(ps::kLumaBitDepth, p.bit_depth_luma_minus8);
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < ps::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

XeHpgStatus encode_hevc_tile_state(const HevcPictureParams& p, ArrayView<uint32_t> out) {
  namespace ts = vcmd::hcp_tile_state;
  namespace msb = st::hcp_tile_position_in_ctb_msb;
  if (out.size() != ts::kDwords || !p.tiles) [[unlikely]] return XeHpgStatus::BadArgument;
  Derived d;
  const XeHpgStatus st = derive(p, &d);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  XeHpgPacket<ts::kDwords> cmd(ts::kHeader);
  cmd.set(ts::kNumberOfTileRows, d.rows - 1u);
  cmd.set(ts::kNumberOfTileColumns, d.columns - 1u);
  // Every tile's first CTB column / row and, where a position remains, the picture's end: 8 bits each, the two high bits in the MSB
  // fields (22 of them).
  const uint32_t* bounds[2] = {d.col_bounds, d.row_bounds};
  const uint32_t counts[2] = {d.columns, d.rows};
  const uint32_t starts[2] = {ts::element0::kStartBit, ts::element1::kStartBit};
  const uint32_t slots[2] = {ts::element0::kCount * 4, ts::element1::kCount * 4};
  const uint16_t msb_dwords[2] = {ts::kCtbColumnPositionMsbDword, ts::kCtbRowPositionMsbDword};
  for (uint32_t axis = 0; axis < 2; ++axis) {
    for (uint32_t i = 0; i <= counts[axis] && i < slots[axis]; ++i) {
      const uint32_t v = bounds[axis][i];
      // Starts are below the picture's 1024 CTBs; an end position the fields cannot hold (10 bits, or no MSB element) is left out:
      // the hardware takes the last tile's end from the picture size.
      if (v > 0x3ff || (v > 0xff && i >= msb::element::kCount)) continue;
      cmd.set(element_field(starts[axis], 8, i, 0, 8), v & 0xffu);
      if (i < msb::element::kCount)
        cmd.set(element_field(uint32_t{msb_dwords[axis]} * 32 + msb::element::kStartBit, msb::element::kElementBits, i, 0, 2), v >> 8);
    }
  }
  if (!cmd.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  for (uint32_t i = 0; i < ts::kDwords; ++i) out[i] = cmd[i];
  return XeHpgStatus::Ok;
}

uint32_t hevc_picture_dwords(const HevcPictureParams& p) { return kHevcPictureDwords + (p.tiles ? kHevcTileStateDwords : 0u); }

XeHpgStatus emit_hevc_picture(XeHpgVideoFrame& frame, IntelMemCommandWriter& w, const HevcPictureParams& p, ArrayView<const HevcReference> refs,
                              const HevcDecodeTarget& t) {
  Derived d;
  XeHpgStatus st = check_all(p, refs, t, &d);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const HevcSurfaceFormat format = format_of(p);
  const bool twelve = p.bit_depth_luma_minus8 == 4 || p.bit_depth_chroma_minus8 == 4;

  uint32_t mode[vcmd::hcp_pipe_mode_select::kDwords];
  st = encode_hevc_pipe_mode_select(ArrayView<uint32_t>(mode, vcmd::hcp_pipe_mode_select::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;

  // 4. HCP_SURFACE_STATE: the decoded picture and the references (the same layout).
  namespace sf = vcmd::hcp_surface_state;
  XeHpgPacket<sf::kDwords> surfaces[2] = {XeHpgPacket<sf::kDwords>(sf::kHeader), XeHpgPacket<sf::kDwords>(sf::kHeader)};
  for (uint32_t i = 0; i < 2; ++i) {
    surfaces[i].set(sf::kSurfacePitch, t.output.pitch - 1u);
    surfaces[i].set(sf::kSurfaceId, i == 0 ? kSurfaceIdDecoded : kSurfaceIdReference);
    surfaces[i].set(sf::kYOffsetForUCb, t.output.uv_row);
    surfaces[i].set(sf::kSurfaceFormat, static_cast<uint32_t>(format));
    surfaces[i].set(sf::kDefaultAlphaValue, twelve ? 0xfff0u : 0xffffu);
  }

  // 5. HCP_PIPE_BUF_ADDR_STATE.
  namespace pb = vcmd::hcp_pipe_buf_addr_state;
  XeHpgPacket<pb::kDwords> buffers(pb::kHeader);
  XeHpgFields& bf = buffers.fields();
  auto put = [&](Field address, uint16_t attributes, uint64_t value, bool tiled) {
    bf.set(address, value);
    set_attributes(bf, attributes, t.mocs, tiled);
  };
  put(pb::kDecodedPictureAddress, pb::kDecodedPictureAddressAttributesDword, t.output.address, t.output.tiled);
  put(pb::kDeblockingFilterLineBufferAddress, pb::kDeblockingFilterLineBufferAddressAttributesDword, t.deblocking_line.address, false);
  put(pb::kDeblockingFilterTileLineBufferAddress, pb::kDeblockingFilterTileLineBufferAddressAttributesDword, t.deblocking_tile_line.address,
      false);
  put(pb::kDeblockingFilterTileColumnBufferAddress, pb::kDeblockingFilterTileColumnBufferAddressAttributesDword,
      t.deblocking_tile_column.address, false);
  put(pb::kMetadataLineBufferAddress, pb::kMetadataLineBufferAddressAttributesDword, t.metadata_line.address, false);
  put(pb::kMetadataTileLineBufferAddress, pb::kMetadataTileLineBufferAddressAttributesDword, t.metadata_tile_line.address, false);
  put(pb::kMetadataTileColumnBufferAddress, pb::kMetadataTileColumnBufferAddressAttributesDword, t.metadata_tile_column.address, false);
  put(pb::kSaoLineBufferAddress, pb::kSaoLineBufferAddressAttributesDword, t.sao_line.address, false);
  put(pb::kSaoTileLineBufferAddress, pb::kSaoTileLineBufferAddressAttributesDword, t.sao_tile_line.address, false);
  put(pb::kSaoTileColumnBufferAddress, pb::kSaoTileColumnBufferAddressAttributesDword, t.sao_tile_column.address, false);
  put(pb::kCurrentMvTemporalBufferAddress, pb::kCurrentMvTemporalBufferAddressAttributesDword, t.mv_buffer.address, false);
  // Empty slots point at the first present reference (or the destination and its MV buffer in an intra picture), so that the
  // hardware never fetches address 0 (the media driver does the same for error concealment).
  uint64_t fill_surface = t.output.address, fill_mv = t.mv_buffer.address;
  for (const HevcReference& r : refs) {
    if (r.present) {
      fill_surface = r.surface;
      fill_mv = r.mv_buffer;
      break;
    }
  }
  for (uint32_t i = 0; i < kHevcRefSlots; ++i) {
    const uint32_t bit0 = pb::element0::kStartBit + i * pb::element0::kElementBits;
    const uint32_t bit1 = pb::element1::kStartBit + i * pb::element1::kElementBits;
    bf.set(Field{static_cast<uint16_t>(bit0 / 32), 0, 64, FieldKind::InPlace}, refs[i].present ? refs[i].surface : fill_surface);
    bf.set(Field{static_cast<uint16_t>(bit1 / 32), 0, 64, FieldKind::InPlace}, refs[i].present ? refs[i].mv_buffer : fill_mv);
  }
  set_attributes(bf, pb::kReferencePictureAddressAttributesDword, t.mocs, t.output.tiled);
  set_attributes(bf, pb::kCollocatedMvTemporalBufferAddressAttributesDword, t.mocs, false);
  put(pb::kMvUpperRightColumnStoreBufferBaseAddress, pb::kMvUpperRightColumnStoreBufferAddressAttributesDword, t.mv_up_right_column.address,
      false);
  put(pb::kIntraPredictionUpperRightColumnStoreBufferBaseAddress, pb::kIntraPredictionUpperRightColumnStoreBufferAddressAttributesDword,
      t.intra_up_right_column.address, false);
  put(pb::kIntraPredictionLeftReconColumnStoreBufferBaseAddress, pb::kIntraPredictionLeftReconColumnStoreBufferAddressAttributesDword,
      t.intra_left_recon_column.address, false);

  // 6. HCP_IND_OBJ_BASE_ADDR_STATE: the bitstream's 4 KiB page and the upper bound on 4 KiB.
  namespace io = vcmd::hcp_ind_obj_base_addr_state;
  XeHpgPacket<io::kDwords> indirect(io::kHeader);
  indirect.set(io::kHcpIndirectBitstreamObjectBaseAddress, t.bitstream.address & ~(kPage - 1));
  set_attributes(indirect.fields(), io::kHcpIndirectBitstreamObjectAddressAttributesDword, t.mocs, false);
  indirect.set(io::kHcpIndirectBitstreamObjectAccessUpperBound, align_up(t.bitstream.address + t.bitstream.bytes, kPage));

  // 7. HCP_QM_STATE, 8. HCP_PIC_STATE, 9. HCP_TILE_STATE.
  uint32_t qm[kHevcQmCommands * kQmDwords];
  if (!encode_qm(p, ArrayView<uint32_t>(qm, kHevcQmCommands * kQmDwords))) [[unlikely]] return XeHpgStatus::BadArgument;
  uint32_t pic[vcmd::hcp_pic_state::kDwords];
  st = encode_hevc_pic_state(p, ArrayView<uint32_t>(pic, vcmd::hcp_pic_state::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  uint32_t tile[vcmd::hcp_tile_state::kDwords] = {};
  if (p.tiles) {
    st = encode_hevc_tile_state(p, ArrayView<uint32_t>(tile, vcmd::hcp_tile_state::kDwords));
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  }
  if (!surfaces[0].ok() || !surfaces[1].ok() || !buffers.ok() || !indirect.ok()) [[unlikely]] return XeHpgStatus::BadArgument;
  if (!w.room(uint64_t{video_pipe_mode_dwords(VideoCodec::Hevc)} + hevc_picture_dwords(p))) [[unlikely]] return XeHpgStatus::NoSpace;

  st = frame.pipe_mode_select(ArrayView<const uint32_t>(mode, vcmd::hcp_pipe_mode_select::kDwords));
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  const ArrayView<const uint32_t> parts[] = {surfaces[0].view(), surfaces[1].view(), buffers.view(), indirect.view(),
                                             ArrayView<const uint32_t>(qm, kHevcQmCommands * kQmDwords),
                                             ArrayView<const uint32_t>(pic, vcmd::hcp_pic_state::kDwords),
                                             ArrayView<const uint32_t>(tile, p.tiles ? vcmd::hcp_tile_state::kDwords : 0u)};
  for (const ArrayView<const uint32_t>& part : parts) {
    if (part.empty()) continue;
    st = frame.command(part);
    if (st != XeHpgStatus::Ok) [[unlikely]] return st;   // (cannot happen: the room was checked)
  }
  return XeHpgStatus::Ok;
}

uint64_t hevc_slice_dwords(const HevcPictureParams& p, ArrayView<const HevcReference> refs, const HevcDecodeTarget& t,
                           ArrayView<const HevcSliceParams> slices) {
  Derived d;
  if (check_all(p, refs, t, &d) != XeHpgStatus::Ok) return 0;
  uint64_t total = 0;
  const XeHpgStatus st = walk_slices(p, d, refs, t, slices, [&](ArrayView<const uint32_t> dwords) {
    total += dwords.size();
    return XeHpgStatus::Ok;
  });
  return st == XeHpgStatus::Ok ? total : 0;
}

XeHpgStatus emit_hevc_slices(XeHpgVideoFrame& frame, IntelMemCommandWriter& w, const HevcPictureParams& p, ArrayView<const HevcReference> refs,
                             const HevcDecodeTarget& t, ArrayView<const HevcSliceParams> slices) {
  Derived d;
  XeHpgStatus st = check_all(p, refs, t, &d);
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  // Every command is encoded (and counted) before the first is written: a failure leaves the writer as it was.
  uint64_t total = 0;
  st = walk_slices(p, d, refs, t, slices, [&](ArrayView<const uint32_t> dwords) {
    total += dwords.size();
    return XeHpgStatus::Ok;
  });
  if (st != XeHpgStatus::Ok) [[unlikely]] return st;
  if (!w.room(total)) [[unlikely]] return XeHpgStatus::NoSpace;
  return walk_slices(p, d, refs, t, slices, [&](ArrayView<const uint32_t> dwords) { return frame.command(dwords); });
}

}  // namespace hardware::intel_xehpg
