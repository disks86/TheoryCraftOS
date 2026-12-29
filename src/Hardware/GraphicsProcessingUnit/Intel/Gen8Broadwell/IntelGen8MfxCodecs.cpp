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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxCodecs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kFlushDwords = 4;
constexpr uint32_t kOffsetLimit = 1u << 29;   // the BSD objects' 28:0 start addresses
constexpr uint32_t kSize24 = 1u << 24;

constexpr bool address_ok(uint64_t address) { return address < kAddressLimit && (address & 63u) == 0; }
constexpr bool mocs_ok(uint8_t mocs) { return mocs < 0x80; }
bool buffer_ok(const Gen8MfxAddress& a) { return address_ok(a.address) && mocs_ok(a.mocs); }

void emit_address(IntelMemCommandWriter& w, const Gen8MfxAddress& a) {
  (void)w.emit(static_cast<uint32_t>(a.address));
  (void)w.emit(static_cast<uint32_t>(a.address >> 32) & 0xffffu);
  (void)w.emit(a.mocs);
}

constexpr uint32_t pack4(const uint8_t* b) {
  return uint32_t{b[0]} | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24);
}
// `count` bytes (up to 4) of `bytes` from `start`, little-endian, the rest 0.
uint32_t pack_bytes(const uint8_t* bytes, uint32_t count, uint32_t start) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4 && start + i < count; ++i) v |= uint32_t{bytes[start + i]} << (8 * i);
  return v;
}

// Dry runs of an emitter into a scratch writer: a refusal shows before the real writer is touched.
template <typename Emit>
MemStatus dry(Emit&& emit) {
  uint32_t space[cmd::kMfxPipeBufAddrStateLength];
  IntelMemCommandWriter probe{ArrayView<uint32_t>(space)};
  return emit(probe);
}

// The buffer commands every picture of these codecs uses, checked together.
struct CommonPlan {
  Gen8MfxPipeMode mode;
  Gen8MfxPipeBuffers buffers;
  Gen8MfxIndirect indirect;
  Gen8MfxBspBuffers bsp;
};

MemStatus check_common(const Gen8MfxSurface& output, const CommonPlan& plan, bool with_bsp) {
  MemStatus s = dry([&](IntelMemCommandWriter& p) { return gen8_mfx_pipe_mode_select(p, plan.mode); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& p) { return gen8_mfx_surface_state(p, output); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& p) { return gen8_mfx_pipe_buf_addr_state(p, plan.buffers); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& p) { return gen8_mfx_ind_obj_base_addr_state(p, plan.indirect); });
  if (s == MemStatus::Ok && with_bsp) s = dry([&](IntelMemCommandWriter& p) { return gen8_mfx_bsp_buf_base_addr_state(p, plan.bsp); });
  return s;
}

constexpr uint64_t kCommonDwords = 2 * kFlushDwords + cmd::kMfxPipeModeSelectLength + cmd::kMfxSurfaceStateLength +
                                   cmd::kMfxPipeBufAddrStateLength + cmd::kMfxIndObjBaseAddrStateLength;

// References into slots: the given ones in their slots, empty slots repeat `fill`.
template <uint32_t N>
void place_references(const uint64_t (&given)[N], uint64_t fill, uint64_t (&slots)[16]) {
  for (uint32_t r = 0; r < 16; ++r) slots[r] = r < N && given[r] != 0 ? given[r] : fill;
}

}  // namespace

// ---------------------------------------------------------------- VC-1

namespace {
bool vc1_picture_ok(const Gen8Vc1Picture& p) {
  const bool mv_mode_ok = p.mv_mode == 0 || p.mv_mode == 1 || p.mv_mode == 8 || p.mv_mode == 9;
  return mv_mode_ok && p.width_mbs - 1 < kGen8MfxMaxMbs && p.height_mbs - 1 < kGen8MfxMaxMbs && p.condover < 4 && p.picture_type < 8 &&
         p.frame_coding_mode < 4 && p.altpquant < 32 && p.pquant < 32 && p.unified_mv_mode < 4 && p.backward_ref_distance < 16 &&
         p.forward_ref_distance < 16 && p.extended_dmv_range < 4 && p.extended_mv_range < 4 && p.altpquant_edge_mask < 16 &&
         p.altpquant_config < 4 && p.raw_coded < 128 && p.mv_table < 8 && p.four_mv_bp_table < 4 && p.two_mv_bp_table < 4 &&
         p.transform_type < 4 && p.mb_mode_table < 8 && p.transform_ac_y < 4 && p.transform_ac_uv < 4 && p.cbp_table < 8;
}
bool compensation_ok(const Gen8Vc1LumaCompensation& c) { return c.scale1 < 64 && c.scale2 < 64 && c.shift1 < 64 && c.shift2 < 64; }
bool pred_ok(const Gen8Vc1PredPipe& p) {
  return p.double_forward < 4 && p.double_backward < 4 && p.single_forward < 4 && p.single_backward < 4 && p.boundary_replication < 16 &&
         compensation_ok(p.single_fwd) && compensation_ok(p.double_fwd) && compensation_ok(p.single_bwd) && compensation_ok(p.double_bwd);
}
bool vc1_slice_ok(const Gen8Vc1Slice& s) {
  const uint32_t byte = s.macroblock_bits >> 3;
  return s.size != 0 && s.size < kSize24 && byte < s.size && byte <= 0xffffu && s.offset < kOffsetLimit && byte < kOffsetLimit - s.offset &&
         s.start_row < 256;
}
}  // namespace

MemStatus gen8_mfd_vc1_long_pic_state(IntelMemCommandWriter& w, const Gen8Vc1Picture& p) {
  if (!vc1_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfdVc1LongPicStateLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t dw2 = ((gen8_vc1_bitplane_pitch(p.width_mbs) - 1) << 24) | (uint32_t{p.dmv_surface_valid} << 15) |
                       (uint32_t{p.implicit_quantizer} << 14) | (uint32_t{p.interpolation_rounder} << 13) | (uint32_t{p.syncmarker} << 12) |
                       (uint32_t{p.mv_mode} << 8) | (uint32_t{p.range_reduction_scale} << 7) | (uint32_t{p.range_reduction} << 6) |
                       (uint32_t{p.loop_filter} << 5) | (uint32_t{p.overlap_smoothing} << 4) | (uint32_t{p.second_field} << 3) |
                       uint32_t{p.advanced_profile};
  const uint32_t dw3 = (uint32_t{p.condover} << 29) | (uint32_t{p.picture_type} << 26) | (uint32_t{p.frame_coding_mode} << 24) |
                       (uint32_t{p.altpquant} << 16) | (uint32_t{p.pquant} << 8) | p.bscale_factor;
  const uint32_t dw4 = (uint32_t{p.unified_mv_mode} << 28) | (uint32_t{p.four_mv_switch} << 27) | (uint32_t{p.fast_uvmc} << 26) |
                       (uint32_t{p.ref_field_polarity} << 25) | (uint32_t{p.two_references} << 24) | (uint32_t{p.backward_ref_distance} << 20) |
                       (uint32_t{p.forward_ref_distance} << 16) | (uint32_t{p.extended_dmv_range} << 10) | (uint32_t{p.extended_mv_range} << 8) |
                       (uint32_t{p.altpquant_edge_mask} << 4) | (uint32_t{p.altpquant_config} << 2) | (uint32_t{p.half_qp} << 1) |
                       uint32_t{p.pquant_uniform};
  const uint32_t dw5 = (uint32_t{p.bitplane_present} << 31) | (uint32_t{p.raw_coded} << 24) | (uint32_t{p.mv_table} << 20) |
                       (uint32_t{p.four_mv_bp_table} << 18) | (uint32_t{p.two_mv_bp_table} << 16) | (uint32_t{p.transform_type} << 12) |
                       (uint32_t{p.transform_type_mb} << 11) | (uint32_t{p.mb_mode_table} << 8) | (uint32_t{p.transform_ac_y} << 6) |
                       (uint32_t{p.transform_ac_uv} << 4) | (uint32_t{p.transform_dc_table} << 3) | p.cbp_table;
  (void)w.emit(cmd::kMfdVc1LongPicState);
  (void)w.emit(((p.height_mbs - 1) << 16) | (p.width_mbs - 1));
  (void)w.emit(dw2);
  (void)w.emit(dw3);
  (void)w.emit(dw4);
  (void)w.emit(dw5);
  return MemStatus::Ok;
}

MemStatus gen8_mfx_vc1_pred_pipe_state(IntelMemCommandWriter& w, const Gen8Vc1PredPipe& p) {
  if (!pred_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxVc1PredPipeStateLength)) [[unlikely]] return MemStatus::NoSpace;
  const auto pair = [](const Gen8Vc1LumaCompensation& c) {
    return (uint32_t{c.shift2} << 24) | (uint32_t{c.shift1} << 16) | (uint32_t{c.scale2} << 8) | c.scale1;
  };
  (void)w.emit(cmd::kMfxVc1PredPipeState);
  (void)w.emit((uint32_t{p.double_forward} << 14) | (uint32_t{p.double_backward} << 12) | (uint32_t{p.single_forward} << 10) |
               (uint32_t{p.single_backward} << 8) | (uint32_t{p.boundary_replication} << 4));
  (void)w.emit(pair(p.single_fwd));
  (void)w.emit(pair(p.double_fwd));
  (void)w.emit(pair(p.single_bwd));
  (void)w.emit(pair(p.double_bwd));
  return MemStatus::Ok;
}

MemStatus gen8_mfx_vc1_directmode_state(IntelMemCommandWriter& w, const Gen8MfxAddress& write, const Gen8MfxAddress& read) {
  if (!buffer_ok(write) || !buffer_ok(read)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxVc1DirectmodeStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxVc1DirectmodeState);
  emit_address(w, write);
  emit_address(w, read);
  return MemStatus::Ok;
}

MemStatus gen8_mfd_vc1_bsd_object(IntelMemCommandWriter& w, const Gen8Vc1Slice& s, uint32_t next_row) {
  if (!vc1_slice_ok(s) || next_row <= s.start_row || next_row > 256) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfdVc1BsdObjectLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t byte = s.macroblock_bits >> 3;
  (void)w.emit(cmd::kMfdVc1BsdObject);
  (void)w.emit(s.size - byte);
  (void)w.emit(s.offset + byte);
  (void)w.emit((s.start_row << 16) | next_row);
  (void)w.emit(s.macroblock_bits & 7u);
  return MemStatus::Ok;
}

bool gen8_vc1_macroblock_bit_offset(ConstByteView data, uint32_t header_bits, bool advanced_profile, uint32_t* out) {
  if (out == nullptr) [[unlikely]] return false;
  if (static_cast<uint64_t>(header_bits) > data.size() * 8) [[unlikely]] return false;
  if (!advanced_profile) {
    *out = header_bits;
    return true;
  }
  // An emulation-prevention byte: 0x03 after two zero bytes, followed by a byte of 0 to 3 (or the end of the data). Every one met
  // before the header's last bit, and one standing right where the macroblock data starts, moves the start by a byte.
  const auto is_epb = [&](uint64_t i, uint32_t zeros) {
    uint8_t next = 0;
    return zeros >= 2 && data[i] == 3 && (!data.try_get(i + 1, &next) || next <= 3);
  };
  uint64_t raw = 0, consumed = 0;
  uint32_t zeros = 0, extra = 0;
  while (consumed < header_bits) {
    if (raw >= data.size()) [[unlikely]] return false;
    if (is_epb(raw, zeros)) {
      ++raw;
      zeros = 0;
      extra += 8;
      continue;
    }
    zeros = data[raw] == 0 ? zeros + 1 : 0;
    ++raw;
    consumed += 8;
  }
  if ((header_bits & 7u) == 0 && raw < data.size() && is_epb(raw, zeros)) extra += 8;
  if (header_bits > UINT32_MAX - extra) [[unlikely]] return false;
  *out = header_bits + extra;
  return true;
}

bool gen8_vc1_pack_bitplane(ConstByteView source, uint32_t width_mbs, uint32_t height_mbs, bool skipped, ByteView destination) {
  if (width_mbs - 1 >= kGen8MfxMaxMbs || height_mbs - 1 >= kGen8MfxMaxMbs) [[unlikely]] return false;
  const uint64_t pitch = gen8_vc1_bitplane_pitch(width_mbs);
  const uint64_t total = uint64_t{width_mbs} * height_mbs;
  if (destination.size() < pitch * height_mbs || (!skipped && source.size() < (total + 1) / 2)) [[unlikely]] return false;
  for (uint32_t y = 0; y < height_mbs; ++y) {
    ByteView row = destination.subview(y * pitch, pitch);
    row.fill(0);
    for (uint32_t x = 0; x < width_mbs; ++x) {
      const uint64_t index = uint64_t{y} * width_mbs + x;
      const uint8_t value = skipped ? uint8_t{2} : static_cast<uint8_t>((source[index / 2] >> ((index & 1) ? 0 : 4)) & 0xfu);
      row[x / 2] = static_cast<uint8_t>(row[x / 2] | (value << ((x & 1) ? 4 : 0)));
    }
  }
  return true;
}

namespace {
struct Vc1Plan {
  CommonPlan common;
  uint64_t dwords = 0;
};

MemStatus plan_vc1(const Gen8Vc1Decode& d, Vc1Plan* plan) {
  const Gen8Vc1Picture& p = d.picture;
  if (!vc1_picture_ok(p) || !pred_ok(d.pred) || d.slices.empty() || d.output_address == 0 || !buffer_ok(d.direct_mv_write) ||
      !buffer_ok(d.direct_mv_read) || (p.bitplane_present && d.bitplane == 0)) [[unlikely]]
    return MemStatus::BadArgument;
  for (uint64_t i = 0; i < d.slices.size(); ++i) {
    const Gen8Vc1Slice& s = d.slices[i];
    if (!vc1_slice_ok(s) || s.start_row >= p.height_mbs || (i != 0 && s.start_row <= d.slices[i - 1].start_row)) [[unlikely]]
      return MemStatus::BadArgument;
  }
  CommonPlan& c = plan->common;
  const bool post = p.loop_filter && !d.skipped;
  c.mode.standard = Gen8MfxStandard::Vc1;
  c.mode.post_deblocking_output = post;
  c.mode.pre_deblocking_output = !post;
  c.buffers.pre_deblocking.address = d.output_address;
  c.buffers.post_deblocking.address = d.output_address;
  c.buffers.intra_row.address = d.intra_row;
  c.buffers.deblocking_row.address = d.deblocking_row;
  const uint64_t fill = d.references[0] != 0 ? d.references[0] : d.references[1] != 0 ? d.references[1] : d.output_address;
  place_references(d.references, fill, c.buffers.references);
  c.indirect.bitstream = d.bitstream;
  c.indirect.bitstream_end = d.bitstream_end;
  c.bsp.bsd_mpc_row.address = d.bsd_mpc_row;
  c.bsp.bitplane.address = d.bitplane;
  const MemStatus s = check_common(d.output, c, true);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  plan->dwords = kCommonDwords + cmd::kMfxBspBufBaseAddrStateLength + cmd::kMfdVc1LongPicStateLength + cmd::kMfxVc1PredPipeStateLength +
                 cmd::kMfxVc1DirectmodeStateLength + cmd::kMfdVc1BsdObjectLength * d.slices.size();
  return MemStatus::Ok;
}
}  // namespace

uint64_t gen8_mfx_vc1_picture_dwords(const Gen8Vc1Decode& d) {
  Vc1Plan plan;
  return plan_vc1(d, &plan) == MemStatus::Ok ? plan.dwords : 0;
}

MemStatus gen8_mfx_vc1_picture(IntelMemCommandWriter& w, const Gen8Vc1Decode& d) {
  Vc1Plan plan;
  const MemStatus planned = plan_vc1(d, &plan);
  if (planned != MemStatus::Ok) [[unlikely]] return planned;
  if (!w.room(plan.dwords)) [[unlikely]] return MemStatus::NoSpace;
  (void)gen8_mfx_flush(w, true);
  (void)gen8_mfx_pipe_mode_select(w, plan.common.mode);
  (void)gen8_mfx_surface_state(w, d.output);
  (void)gen8_mfx_pipe_buf_addr_state(w, plan.common.buffers);
  (void)gen8_mfx_ind_obj_base_addr_state(w, plan.common.indirect);
  (void)gen8_mfx_bsp_buf_base_addr_state(w, plan.common.bsp);
  (void)gen8_mfd_vc1_long_pic_state(w, d.picture);
  (void)gen8_mfx_vc1_pred_pipe_state(w, d.pred);
  (void)gen8_mfx_vc1_directmode_state(w, d.direct_mv_write, d.direct_mv_read);
  for (uint64_t i = 0; i < d.slices.size(); ++i) {
    const uint32_t next = i + 1 == d.slices.size() ? d.picture.height_mbs : d.slices[i + 1].start_row;
    (void)gen8_mfd_vc1_bsd_object(w, d.slices[i], next);
  }
  (void)gen8_mfx_flush(w, false);
  return w.ok() ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------- JPEG

namespace {
constexpr uint32_t kJpegMaxBlocks = 1u << 13;

bool jpeg_picture_ok(const Gen8JpegPicture& p) {
  return p.input_format < 8 && p.rotation < 4 && p.output_format < 16 && p.width_blocks - 1 < kJpegMaxBlocks &&
         p.height_blocks - 1 < kJpegMaxBlocks;
}
bool jpeg_scan_ok(const Gen8JpegScan& s) {
  return s.size != 0 && s.offset < kOffsetLimit && s.mcu_column < kJpegMaxBlocks && s.mcu_row < kJpegMaxBlocks && s.components != 0 &&
         s.components < 8 && s.mcu_count - 1 < (1u << 26) - 1;
}
// A DHT table's counts may not code more values than it has (ITU T.81 B.2.4.2: DC 12 at most here, AC 162).
bool huffman_ok(const Gen8JpegHuffman& h) {
  uint32_t dc = 0, ac = 0;
  for (uint8_t c : h.dc_bits) dc += c;
  for (uint8_t c : h.ac_bits) ac += c;
  return h.id <= 1 && dc <= 12 && ac <= 162;
}
}  // namespace

MemStatus gen8_mfx_jpeg_pic_state(IntelMemCommandWriter& w, const Gen8JpegPicture& p) {
  if (!jpeg_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxJpegPicStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxJpegPicState);
  (void)w.emit((uint32_t{p.vertical_up_sampling} << 20) | (uint32_t{p.horizontal_down_sampling} << 18) |
               (uint32_t{p.vertical_down_sampling} << 17) | (uint32_t{p.average_down_sampling} << 16) | (uint32_t{p.output_format} << 8) |
               (uint32_t{p.rotation} << 4) | p.input_format);
  (void)w.emit(((p.height_blocks - 1) << 16) | (p.width_blocks - 1));
  return MemStatus::Ok;
}

MemStatus gen8_mfx_jpeg_huff_table_state(IntelMemCommandWriter& w, const Gen8JpegHuffman& h) {
  if (!huffman_ok(h)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxJpegHuffTableStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxJpegHuffTableState);
  (void)w.emit(h.id);
  for (uint32_t i = 0; i < 12; i += 4) (void)w.emit(pack4(h.dc_bits + i));
  for (uint32_t i = 0; i < 12; i += 4) (void)w.emit(pack4(h.dc_values + i));
  for (uint32_t i = 0; i < 16; i += 4) (void)w.emit(pack4(h.ac_bits + i));
  for (uint32_t i = 0; i < 160; i += 4) (void)w.emit(pack4(h.ac_values + i));
  (void)w.emit(pack_bytes(h.ac_values, 162, 160));   // the last two values in bits 15:0
  return MemStatus::Ok;
}

MemStatus gen8_mfd_jpeg_bsd_object(IntelMemCommandWriter& w, const Gen8JpegScan& s) {
  if (!jpeg_scan_ok(s)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfdJpegBsdObjectLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfdJpegBsdObject);
  (void)w.emit(s.size);
  (void)w.emit(s.offset);
  (void)w.emit((s.mcu_column << 16) | s.mcu_row);
  (void)w.emit((uint32_t{s.interleaved} << 30) | (uint32_t{s.components} << 27) | s.mcu_count);
  (void)w.emit(s.restart_interval);
  return MemStatus::Ok;
}

namespace {
struct JpegPlan {
  CommonPlan common;
  uint64_t dwords = 0;
};

MemStatus plan_jpeg(const Gen8JpegDecode& d, JpegPlan* plan) {
  if (!jpeg_picture_ok(d.picture) || d.output_address == 0 || d.output.interleaved_chroma || d.scans.empty() || d.huffman.empty() ||
      d.huffman.size() > 2 || d.quant.empty() || d.quant.size() > 4) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t ids = 0, types = 0;
  for (const Gen8JpegHuffman& h : d.huffman) {
    if (!huffman_ok(h) || (ids & (1u << h.id)) != 0) [[unlikely]] return MemStatus::BadArgument;
    ids |= 1u << h.id;
  }
  for (const Gen8JpegQuant& q : d.quant) {
    if (q.type > 3 || (types & (1u << q.type)) != 0) [[unlikely]] return MemStatus::BadArgument;
    types |= 1u << q.type;
  }
  for (const Gen8JpegScan& s : d.scans)
    if (!jpeg_scan_ok(s)) [[unlikely]] return MemStatus::BadArgument;
  CommonPlan& c = plan->common;
  c.mode.standard = Gen8MfxStandard::Jpeg;
  c.mode.pre_deblocking_output = true;
  c.buffers.pre_deblocking.address = d.output_address;
  c.buffers.post_deblocking.address = d.output_address;
  c.indirect.bitstream = d.bitstream;
  c.indirect.bitstream_end = d.bitstream_end;
  const MemStatus s = check_common(d.output, c, false);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  plan->dwords = kCommonDwords + cmd::kMfxJpegPicStateLength + cmd::kMfxJpegHuffTableStateLength * d.huffman.size() +
                 cmd::kMfxQmStateLength * d.quant.size() + cmd::kMfdJpegBsdObjectLength * d.scans.size();
  return MemStatus::Ok;
}
}  // namespace

uint64_t gen8_mfx_jpeg_picture_dwords(const Gen8JpegDecode& d) {
  JpegPlan plan;
  return plan_jpeg(d, &plan) == MemStatus::Ok ? plan.dwords : 0;
}

MemStatus gen8_mfx_jpeg_picture(IntelMemCommandWriter& w, const Gen8JpegDecode& d) {
  JpegPlan plan;
  const MemStatus planned = plan_jpeg(d, &plan);
  if (planned != MemStatus::Ok) [[unlikely]] return planned;
  if (!w.room(plan.dwords)) [[unlikely]] return MemStatus::NoSpace;
  // 13.3, JPEG step 1 (PRM order): the indirect base before the buffers.
  (void)gen8_mfx_flush(w, true);
  (void)gen8_mfx_pipe_mode_select(w, plan.common.mode);
  (void)gen8_mfx_surface_state(w, d.output);
  (void)gen8_mfx_ind_obj_base_addr_state(w, plan.common.indirect);
  (void)gen8_mfx_pipe_buf_addr_state(w, plan.common.buffers);
  (void)gen8_mfx_jpeg_pic_state(w, d.picture);
  for (const Gen8JpegHuffman& h : d.huffman) (void)gen8_mfx_jpeg_huff_table_state(w, h);
  for (const Gen8JpegQuant& q : d.quant) (void)gen8_mfx_qm_state(w, q.type, ConstByteView(q.raster, 64));
  for (const Gen8JpegScan& s : d.scans) (void)gen8_mfd_jpeg_bsd_object(w, s);
  (void)gen8_mfx_flush(w, false);
  return w.ok() ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------- VP8

namespace {
constexpr bool delta_ok(int8_t v) { return v >= -63 && v <= 63; }

bool vp8_picture_ok(const Gen8Vp8Picture& p) {
  if (p.width_mbs - 1 >= kGen8MfxMaxMbs || p.height_mbs - 1 >= kGen8MfxMaxMbs || p.log2_partitions > 3 || p.sharpness > 7) [[unlikely]]
    return false;
  for (uint8_t level : p.filter_level)
    if (level > 63) [[unlikely]] return false;
  for (const auto& segment : p.quant)
    for (uint16_t q : segment)
      if (q > 511) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i)
    if (!delta_ok(p.ref_lf_delta[i]) || !delta_ok(p.mode_lf_delta[i])) [[unlikely]] return false;
  return buffer_ok(p.coeff_probs) && p.coeff_probs.address != 0 && buffer_ok(p.segmentation_map);
}
bool vp8_partitions_ok(const Gen8Vp8Picture& p, const Gen8Vp8Partitions& t) {
  if (t.bool_count > 31 || t.first_mb_bit > 7) [[unlikely]] return false;
  const uint32_t used = 1u + (1u << p.log2_partitions);
  for (uint32_t i = 0; i < used; ++i)
    if (t.size[i] == 0 || t.size[i] >= kSize24) [[unlikely]] return false;
  return true;
}
uint32_t pack_delta(const int8_t (&d)[4]) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= (static_cast<uint32_t>(d[i]) & 0x7fu) << (8 * i);
  return v;
}
bool vp8_filtered(const Gen8Vp8Picture& p) {
  if (!p.segmentation) return p.filter_level[0] != 0;
  return (p.filter_level[0] | p.filter_level[1] | p.filter_level[2] | p.filter_level[3]) != 0;
}
}  // namespace

MemStatus gen8_mfx_vp8_pic_state(IntelMemCommandWriter& w, const Gen8Vp8Picture& p) {
  if (!vp8_picture_ok(p)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfxVp8PicStateLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMfxVp8PicState);
  (void)w.emit(((p.height_mbs - 1) << 16) | (p.width_mbs - 1));
  (void)w.emit((uint32_t{p.log2_partitions} << 24) | (uint32_t{p.sharpness} << 16) | (uint32_t{p.altref_sign_bias} << 13) |
               (uint32_t{p.golden_sign_bias} << 12) | (uint32_t{p.mode_ref_lf_delta} << 11) | (uint32_t{p.mb_no_coeff_skip} << 10) |
               (uint32_t{p.update_mb_segment_map} << 9) | (uint32_t{p.segmentation} << 8) | (uint32_t{p.segment_stream_in} << 7) |
               (uint32_t{p.segment_stream_out} << 6) | (uint32_t{p.key_frame} << 5) | (uint32_t{p.simple_filter} << 4) |
               (uint32_t{p.chroma_full_pixel} << 1) | uint32_t{p.bilinear_mc});
  (void)w.emit(pack4(p.filter_level) & 0x3f3f3f3fu);
  for (const auto& q : p.quant) {
    (void)w.emit((uint32_t{q[1]} << 16) | q[0]);   // Y1 AC, DC
    (void)w.emit((uint32_t{q[3]} << 16) | q[2]);   // UV AC, DC
    (void)w.emit((uint32_t{q[5]} << 16) | q[4]);   // Y2 AC, DC
  }
  emit_address(w, p.coeff_probs);
  (void)w.emit(pack_bytes(p.segment_tree_probs, 3, 0));
  (void)w.emit((uint32_t{p.prob_skip_false} << 24) | (uint32_t{p.prob_intra} << 16) | (uint32_t{p.prob_last} << 8) | p.prob_golden);
  (void)w.emit(pack4(p.y_mode_probs));
  (void)w.emit(pack_bytes(p.uv_mode_probs, 3, 0));
  for (const auto& component : p.mv_probs)
    for (uint32_t i = 0; i < 20; i += 4) (void)w.emit(pack_bytes(component, 19, i));
  (void)w.emit(pack_delta(p.ref_lf_delta));
  (void)w.emit(pack_delta(p.mode_lf_delta));
  emit_address(w, p.segmentation_map);
  return MemStatus::Ok;
}

MemStatus gen8_mfd_vp8_bsd_object(IntelMemCommandWriter& w, const Gen8Vp8Picture& p, const Gen8Vp8Partitions& t) {
  if (!vp8_picture_ok(p) || !vp8_partitions_ok(p, t)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfdVp8BsdObjectLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t used = 1u + (1u << p.log2_partitions);
  (void)w.emit(cmd::kMfdVp8BsdObject);
  (void)w.emit((uint32_t{t.bool_count} << 16) | (uint32_t{t.bool_range} << 8) | (uint32_t{p.log2_partitions} << 4) | t.first_mb_bit);
  (void)w.emit(uint32_t{t.bool_value} << 24);
  for (uint32_t i = 0; i < 9; ++i) {
    (void)w.emit(i < used ? t.size[i] : 0u);
    (void)w.emit(i < used ? t.offset[i] : 0u);
  }
  (void)w.emit(0u);
  return MemStatus::Ok;
}

namespace {
struct Vp8Plan {
  CommonPlan common;
  uint64_t dwords = 0;
};

MemStatus plan_vp8(const Gen8Vp8Decode& d, Vp8Plan* plan) {
  if (!vp8_picture_ok(d.picture) || !vp8_partitions_ok(d.picture, d.partitions) || d.output_address == 0) [[unlikely]]
    return MemStatus::BadArgument;
  CommonPlan& c = plan->common;
  const bool post = vp8_filtered(d.picture);
  c.mode.standard = Gen8MfxStandard::Vp8;
  c.mode.post_deblocking_output = post;
  c.mode.pre_deblocking_output = !post;
  c.buffers.pre_deblocking.address = d.output_address;
  c.buffers.post_deblocking.address = d.output_address;
  c.buffers.intra_row.address = d.intra_row;
  c.buffers.deblocking_row.address = d.deblocking_row;
  uint64_t fill = d.output_address;
  for (uint64_t r : d.references)
    if (r != 0) {
      fill = r;
      break;
    }
  place_references(d.references, fill, c.buffers.references);
  c.indirect.bitstream = d.bitstream;
  c.indirect.bitstream_end = d.bitstream_end;
  c.bsp.bsd_mpc_row.address = d.bsd_mpc_row;
  c.bsp.mpr_row.address = d.mpr_row;
  const MemStatus s = check_common(d.output, c, true);
  if (s != MemStatus::Ok) [[unlikely]] return s;
  plan->dwords = kCommonDwords + cmd::kMfxBspBufBaseAddrStateLength + cmd::kMfxVp8PicStateLength + cmd::kMfdVp8BsdObjectLength;
  return MemStatus::Ok;
}
}  // namespace

uint64_t gen8_mfx_vp8_picture_dwords(const Gen8Vp8Decode& d) {
  Vp8Plan plan;
  return plan_vp8(d, &plan) == MemStatus::Ok ? plan.dwords : 0;
}

MemStatus gen8_mfx_vp8_picture(IntelMemCommandWriter& w, const Gen8Vp8Decode& d) {
  Vp8Plan plan;
  const MemStatus planned = plan_vp8(d, &plan);
  if (planned != MemStatus::Ok) [[unlikely]] return planned;
  if (!w.room(plan.dwords)) [[unlikely]] return MemStatus::NoSpace;
  (void)gen8_mfx_flush(w, true);
  (void)gen8_mfx_pipe_mode_select(w, plan.common.mode);
  (void)gen8_mfx_surface_state(w, d.output);
  (void)gen8_mfx_pipe_buf_addr_state(w, plan.common.buffers);
  (void)gen8_mfx_ind_obj_base_addr_state(w, plan.common.indirect);   // 13.3 VP8 step 1: before the picture state
  (void)gen8_mfx_bsp_buf_base_addr_state(w, plan.common.bsp);
  (void)gen8_mfx_vp8_pic_state(w, d.picture);
  (void)gen8_mfd_vp8_bsd_object(w, d.picture, d.partitions);
  (void)gen8_mfx_flush(w, false);
  return w.ok() ? MemStatus::Ok : MemStatus::NoSpace;
}

}  // namespace hardware::intel_gen8
