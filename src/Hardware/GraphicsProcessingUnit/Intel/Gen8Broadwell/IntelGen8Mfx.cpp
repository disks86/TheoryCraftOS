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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Mfx.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kFlushDwords = 4;

constexpr uint64_t round_page(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }

// An address the 31:6 (or 31:12) low dword and the 15:0 high dword can hold.
constexpr bool address_ok(uint64_t address, uint64_t alignment) { return address < kAddressLimit && (address & (alignment - 1)) == 0; }
constexpr bool mocs_ok(uint8_t mocs) { return mocs < 0x80; }
bool buffer_ok(const Gen8MfxAddress& a, uint64_t alignment) { return address_ok(a.address, alignment) && mocs_ok(a.mocs); }

// Address (low, high) then the MOCS dword (arbitration priority 0, the highest).
void emit_address(IntelMemCommandWriter& w, const Gen8MfxAddress& a) {
  (void)w.emit(static_cast<uint32_t>(a.address));
  (void)w.emit(static_cast<uint32_t>(a.address >> 32) & 0xffffu);
  (void)w.emit(a.mocs);
}
void emit_address64(IntelMemCommandWriter& w, uint64_t address) {
  (void)w.emit(static_cast<uint32_t>(address));
  (void)w.emit(static_cast<uint32_t>(address >> 32) & 0xffffu);
}

constexpr uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                 41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

}  // namespace

// ---------------------------------------------------------------- scratch

MemStatus gen8_mfx_scratch(Gen8MfxStandard standard, uint32_t width_mbs, uint32_t height_mbs, bool interlaced, Gen8MfxScratch* out) {
  if (out == nullptr || width_mbs == 0 || height_mbs == 0 || width_mbs > kGen8MfxMaxMbs || height_mbs > kGen8MfxMaxMbs) [[unlikely]]
    return MemStatus::BadArgument;
  const uint64_t w = width_mbs, h = height_mbs;
  Gen8MfxScratch s;
  switch (standard) {
    case Gen8MfxStandard::Avc:
      s.intra_row = w * 64;
      s.deblocking_row = w * 64 * 4;
      s.bsd_mpc_row = w * 64 * 2;
      s.mpr_row = w * 64 * 2;
      s.direct_mv = w * h * 128;
      s.direct_mv_count = 1;
      break;
    case Gen8MfxStandard::Mpeg2:
      s.bsd_mpc_row = w * 96;
      break;
    case Gen8MfxStandard::Vc1:
      s.intra_row = w * 64;
      s.deblocking_row = w * 7 * 64;
      s.bsd_mpc_row = w * 96;
      s.direct_mv = 128 * h * 64;   // the hardware assumes 128 macroblocks of width (13.3)
      s.direct_mv_count = interlaced ? 2 : 1;
      s.bitplane = ((w + 1) / 2) * h;
      break;
    case Gen8MfxStandard::Jpeg:
      break;   // no row stores
    case Gen8MfxStandard::Vp8:
      s.intra_row = w * 64;
      s.deblocking_row = w * 64 * 4;
      s.bsd_mpc_row = w * 64 * 2;
      s.mpr_row = w * 64 * 2;
      s.segmentation = ((w + 3) / 4) * 64 * h;
      break;
    default:
      return MemStatus::BadArgument;
  }
  s.intra_row = round_page(s.intra_row);
  s.deblocking_row = round_page(s.deblocking_row);
  s.bsd_mpc_row = round_page(s.bsd_mpc_row);
  s.mpr_row = round_page(s.mpr_row);
  s.direct_mv = round_page(s.direct_mv);
  s.bitplane = round_page(s.bitplane);
  s.segmentation = round_page(s.segmentation);
  *out = s;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- common commands

MemStatus gen8_mfx_flush(IntelMemCommandWriter& w, bool invalidate_video_cache) {
  if (!w.room(kFlushDwords)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(hw::kMiFlushDw | (invalidate_video_cache ? hw::kMiFlushDwInvalidateVideo : 0u));
  (void)w.emit(0u);
  (void)w.emit(0u);
  (void)w.emit(0u);
  return MemStatus::Ok;
}

namespace {
bool standard_ok(Gen8MfxStandard s) {
  const uint32_t v = static_cast<uint32_t>(s);
  return v <= 3 || v == 5;
}
}  // namespace

MemStatus gen8_mfx_pipe_mode_select(IntelMemCommandWriter& w, const Gen8MfxPipeMode& mode) {
  // 13.1 step 4: exactly one output.
  if (!standard_ok(mode.standard) || mode.pre_deblocking_output == mode.post_deblocking_output) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxPipeModeSelectLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t dw1 = static_cast<uint32_t>(mode.standard) | (mode.encode ? 1u << 4 : 0u) | (mode.pre_deblocking_output ? 1u << 8 : 0u) |
                       (mode.post_deblocking_output ? 1u << 9 : 0u) | (mode.stream_out ? 1u << 10 : 0u) |
                       (mode.error_status_report ? 1u << 11 : 0u) | (1u << 17);   // long format, VLD mode (bits 16:15 = 0)
  (void)w.emit(cmd::kMfxPipeModeSelect);
  (void)w.emit(dw1);
  (void)w.emit(0u);   // DW2 = 0 (section 19: what both drivers write on Gen8)
  (void)w.emit(mode.error_status_report ? mode.error_report_id : 0u);
  (void)w.emit(0u);
  return MemStatus::Ok;
}

MemStatus gen8_mfx_surface_state(IntelMemCommandWriter& w, const Gen8MfxSurface& s) {
  const bool format_ok = s.format == Gen8MfxSurfaceFormat::Planar420 || s.format == Gen8MfxSurfaceFormat::Monochrome;
  if (!format_ok || s.surface_id > 15 || s.width - 1 >= (1u << 14) || s.height - 1 >= (1u << 14) || s.pitch - 1 >= (1u << 17) ||
      s.cb_row_offset >= (1u << 15) || s.cr_row_offset >= (1u << 16)) [[unlikely]]
    return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxSurfaceStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxSurfaceState);
  (void)w.emit(s.surface_id);
  (void)w.emit(((s.height - 1) << 18) | ((s.width - 1) << 4));
  (void)w.emit((static_cast<uint32_t>(s.format) << 28) | (s.interleaved_chroma ? 1u << 27 : 0u) | ((s.pitch - 1) << 3) | (1u << 1) | 1u);
  (void)w.emit(s.cb_row_offset);
  (void)w.emit(s.cr_row_offset);
  return MemStatus::Ok;
}

MemStatus gen8_mfx_pipe_buf_addr_state(IntelMemCommandWriter& w, const Gen8MfxPipeBuffers& b) {
  const Gen8MfxAddress* singles[] = {&b.pre_deblocking, &b.post_deblocking, &b.original, &b.stream_out, &b.intra_row, &b.deblocking_row,
                                     &b.status, &b.ildb_stream_out, &b.ildb_stream_out2};
  for (const Gen8MfxAddress* a : singles)
    if (!buffer_ok(*a, 64)) [[unlikely]] return MemStatus::BadArgument;
  for (uint64_t r : b.references)
    if (!address_ok(r, 64)) [[unlikely]] return MemStatus::BadArgument;
  if (!mocs_ok(b.references_mocs)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxPipeBufAddrStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxPipeBufAddrState);
  emit_address(w, b.pre_deblocking);
  emit_address(w, b.post_deblocking);
  emit_address(w, b.original);
  emit_address(w, b.stream_out);
  emit_address(w, b.intra_row);
  emit_address(w, b.deblocking_row);
  for (uint64_t r : b.references) emit_address64(w, r);
  (void)w.emit(b.references_mocs);
  emit_address(w, b.status);
  emit_address(w, b.ildb_stream_out);
  emit_address(w, b.ildb_stream_out2);
  return MemStatus::Ok;
}

MemStatus gen8_mfx_ind_obj_base_addr_state(IntelMemCommandWriter& w, const Gen8MfxIndirect& i) {
  const Gen8MfxAddress* bases[] = {&i.bitstream, &i.mv, &i.it_coefficients, &i.it_deblocking, &i.pak_bse};
  const uint64_t ends[] = {i.bitstream_end, i.mv_end, i.it_coefficients_end, i.it_deblocking_end, i.pak_bse_end};
  for (const Gen8MfxAddress* a : bases)
    if (!buffer_ok(*a, kPage)) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t k = 0; k < 5; ++k)
    if (!address_ok(ends[k], kPage) || (ends[k] != 0 && ends[k] <= bases[k]->address)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxIndObjBaseAddrStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxIndObjBaseAddrState);
  for (uint32_t k = 0; k < 5; ++k) {
    emit_address(w, *bases[k]);
    emit_address64(w, ends[k]);
  }
  return MemStatus::Ok;
}

MemStatus gen8_mfx_bsp_buf_base_addr_state(IntelMemCommandWriter& w, const Gen8MfxBspBuffers& b) {
  if (!buffer_ok(b.bsd_mpc_row, 64) || !buffer_ok(b.mpr_row, 64) || !buffer_ok(b.bitplane, 64)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxBspBufBaseAddrStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxBspBufBaseAddrState);
  emit_address(w, b.bsd_mpc_row);
  emit_address(w, b.mpr_row);
  emit_address(w, b.bitplane);
  return MemStatus::Ok;
}

MemStatus gen8_mfx_qm_state(IntelMemCommandWriter& w, uint32_t type, ConstByteView matrix) {
  if (type > 3 || matrix.size() > 64) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxQmStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxQmState);
  (void)w.emit(type);
  for (uint32_t d = 0; d < 16; ++d) {
    uint32_t value = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      const uint64_t index = uint64_t{d} * 4 + b;
      value |= index < matrix.size() ? uint32_t{matrix[index]} << (8 * b) : 0u;
    }
    (void)w.emit(value);
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- MPEG-2

namespace {
bool mpeg2_picture_ok(const Gen8Mpeg2Picture& p) {
  for (const auto& direction : p.f_code)
    for (uint8_t f : direction)
      if (f > 15) return false;
  return p.intra_dc_precision <= 3 && p.picture_structure >= 1 && p.picture_structure <= 3 && p.picture_coding_type >= 1 &&
         p.picture_coding_type <= 3 && p.width_mbs - 1 < kGen8MfxMaxMbs && p.height_mbs - 1 < kGen8MfxMaxMbs;
}
}  // namespace

MemStatus gen8_mfx_mpeg2_pic_state(IntelMemCommandWriter& w, const Gen8Mpeg2Picture& p) {
  if (!mpeg2_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxMpeg2PicStateLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t dw1 = (uint32_t{p.f_code[1][1]} << 28) | (uint32_t{p.f_code[1][0]} << 24) | (uint32_t{p.f_code[0][1]} << 20) |
                       (uint32_t{p.f_code[0][0]} << 16) | (uint32_t{p.intra_dc_precision} << 14) | (uint32_t{p.picture_structure} << 12) |
                       (uint32_t{p.top_field_first} << 11) | (uint32_t{p.frame_pred_frame_dct} << 10) |
                       (uint32_t{p.concealment_motion_vectors} << 9) | (uint32_t{p.q_scale_type} << 8) | (uint32_t{p.intra_vlc_format} << 7) |
                       (uint32_t{p.alternate_scan} << 6);
  (void)w.emit(cmd::kMfxMpeg2PicState);
  (void)w.emit(dw1);
  (void)w.emit(uint32_t{p.picture_coding_type} << 9);
  (void)w.emit((p.slice_concealment_disable ? 1u << 31 : 0u) | ((p.height_mbs - 1) << 16) | (p.width_mbs - 1));
  for (uint32_t i = 4; i < cmd::kMfxMpeg2PicStateLength; ++i) (void)w.emit(0u);   // the encoder's rate-control dwords
  return MemStatus::Ok;
}

void gen8_mpeg2_raster_from_zigzag(const uint8_t (&zigzag)[64], uint8_t (&raster)[64]) {
  for (uint32_t i = 0; i < 64; ++i) raster[kZigzag[i]] = zigzag[i];
}

namespace {
bool mpeg2_slice_ok(const Gen8Mpeg2Slice& s, uint32_t next_column, uint32_t next_row) {
  return s.size != 0 && s.macroblock_byte < s.size && s.macroblock_bit < 8 && s.offset <= (1u << 29) - 1 &&
         s.macroblock_byte <= (1u << 29) - 1 - s.offset && s.column < 256 && s.row < 256 && s.macroblocks - 1 < 255 &&
         s.quantiser_scale_code < 32 && next_column < 256 && next_row < 512;
}
}  // namespace

MemStatus gen8_mfx_mpeg2_bsd_object(IntelMemCommandWriter& w, const Gen8Mpeg2Slice& s, uint32_t next_column, uint32_t next_row, bool last) {
  if (!mpeg2_slice_ok(s, next_column, next_row)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfdMpeg2BsdObjectLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfdMpeg2BsdObject);
  (void)w.emit(s.size - s.macroblock_byte);
  (void)w.emit(s.offset + s.macroblock_byte);
  (void)w.emit((s.column << 24) | (s.row << 16) | (s.macroblocks << 8) | (last ? (1u << 5) | (1u << 3) : 0u) | s.macroblock_bit);
  (void)w.emit((uint32_t{s.quantiser_scale_code} << 24) | (next_row << 8) | next_column);
  return MemStatus::Ok;
}

MemStatus gen8_mfx_mpeg2_picture(IntelMemCommandWriter& w, const Gen8Mpeg2Decode& d) {
  const Gen8Mpeg2Picture& p = d.picture;
  if (!mpeg2_picture_ok(p) || d.slices.empty() || d.output_address == 0) [[unlikely]] return MemStatus::BadArgument;
  if ((!d.intra_matrix.empty() && d.intra_matrix.size() != 64) || (!d.non_intra_matrix.empty() && d.non_intra_matrix.size() != 64)) [[unlikely]]
    return MemStatus::BadArgument;
  const bool field = p.picture_structure != 3;
  const uint32_t rows = field ? (p.height_mbs + 1) / 2 : p.height_mbs;
  const uint32_t shift = field && d.positions_in_frame_rows ? 1 : 0;
  // The slices in order inside the picture, each with the next one's position.
  uint32_t previous = 0;
  for (uint64_t i = 0; i < d.slices.size(); ++i) {
    const Gen8Mpeg2Slice& s = d.slices[i];
    const uint32_t row = s.row >> shift;
    const uint32_t position = row * p.width_mbs + s.column;
    if (s.column >= p.width_mbs || row >= rows || (i != 0 && position <= previous)) [[unlikely]] return MemStatus::BadArgument;
    if (!mpeg2_slice_ok(s, 0, 0)) [[unlikely]] return MemStatus::BadArgument;
    previous = position;
  }
  // Everything the commands refuse, checked before the first dword.
  Gen8MfxPipeBuffers buffers;
  buffers.pre_deblocking.address = d.output_address;
  buffers.post_deblocking.address = d.output_address;   // 13.1 step 4: both at the picture, one enabled
  uint64_t last_reference = 0;
  for (uint32_t r = 0; r < 16; ++r) {
    if (r < 2 && d.references[r] != 0) last_reference = d.references[r];
    buffers.references[r] = r < 2 && d.references[r] != 0 ? d.references[r] : last_reference;
  }
  Gen8MfxIndirect indirect;
  indirect.bitstream = d.bitstream;
  indirect.bitstream_end = d.bitstream_end;
  Gen8MfxBspBuffers bsp;
  bsp.bsd_mpc_row.address = d.bsd_row_store;
  Gen8MfxPipeMode mode;
  mode.standard = Gen8MfxStandard::Mpeg2;
  mode.pre_deblocking_output = true;
  const uint64_t needed = 2 * kFlushDwords + cmd::kMfxPipeModeSelectLength + cmd::kMfxSurfaceStateLength + cmd::kMfxPipeBufAddrStateLength +
                          cmd::kMfxIndObjBaseAddrStateLength + cmd::kMfxBspBufBaseAddrStateLength + cmd::kMfxMpeg2PicStateLength +
                          cmd::kMfxQmStateLength * ((d.intra_matrix.empty() ? 0u : 1u) + (d.non_intra_matrix.empty() ? 0u : 1u)) +
                          cmd::kMfdMpeg2BsdObjectLength * d.slices.size();
  // Dry runs of the commands with arguments, into a scratch writer: any refusal comes before the real writer is touched.
  const auto dry = [](auto&& emit) {
    uint32_t space[cmd::kMfxPipeBufAddrStateLength];
    IntelMemCommandWriter probe{ArrayView<uint32_t>(space)};
    return emit(probe);
  };
  MemStatus s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_surface_state(probe, d.output); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_pipe_buf_addr_state(probe, buffers); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_ind_obj_base_addr_state(probe, indirect); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& probe) { return gen8_mfx_bsp_buf_base_addr_state(probe, bsp); });
  if (s != MemStatus::Ok) [[unlikely]] return s;
  if (!w.room(needed)) [[unlikely]] return MemStatus::NoSpace;

  (void)gen8_mfx_flush(w, true);
  (void)gen8_mfx_pipe_mode_select(w, mode);
  (void)gen8_mfx_surface_state(w, d.output);
  (void)gen8_mfx_pipe_buf_addr_state(w, buffers);
  (void)gen8_mfx_ind_obj_base_addr_state(w, indirect);
  (void)gen8_mfx_bsp_buf_base_addr_state(w, bsp);
  (void)gen8_mfx_mpeg2_pic_state(w, p);
  if (!d.intra_matrix.empty()) (void)gen8_mfx_qm_state(w, 0, d.intra_matrix);
  if (!d.non_intra_matrix.empty()) (void)gen8_mfx_qm_state(w, 1, d.non_intra_matrix);
  for (uint64_t i = 0; i < d.slices.size(); ++i) {
    const bool last = i + 1 == d.slices.size();
    Gen8Mpeg2Slice slice = d.slices[i];
    slice.row >>= shift;
    const uint32_t next_row = last ? rows : d.slices[i + 1].row >> shift;
    const uint32_t next_column = last ? 0 : d.slices[i + 1].column;
    (void)gen8_mfx_mpeg2_bsd_object(w, slice, next_column, next_row, last);
  }
  (void)gen8_mfx_flush(w, false);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen8
