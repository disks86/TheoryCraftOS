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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8MfxPak.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8VideoStatus.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kFlushDwords = 4;
constexpr uint32_t kMaxInsertDwords = 0xfffu;   // the 12-bit length field holds the payload dwords
constexpr uint32_t kSecondLevel = 1u << 22;
constexpr uint32_t kPpgtt = 1u << 8;
// DW3 bits the PAK object builds itself: intra (13), the forced DC flags (19:17) and the MV count format (22:20).
constexpr uint32_t kPakOwnedBits = (1u << 13) | (0x3fu << 17);

uint16_t reciprocal(uint8_t entry) {
  const uint32_t r = 65536u / entry;
  return static_cast<uint16_t>(r > 0xffffu ? 0xffffu : r);
}

template <uint32_t N>
bool transpose_reciprocals(const uint8_t (&list)[N * N], uint16_t* out) {
  for (uint32_t i = 0; i < N; ++i)
    for (uint32_t j = 0; j < N; ++j) {
      const uint8_t entry = list[j * N + i];
      if (entry == 0) [[unlikely]] return false;
      out[i * N + j] = reciprocal(entry);
    }
  return true;
}

void emit_fqm(IntelMemCommandWriter& w, uint32_t type, const uint16_t* values, uint32_t count) {
  (void)w.emit(cmd::kMfxFqmState);
  (void)w.emit(type);
  for (uint32_t d = 0; d < 32; ++d) {
    const uint32_t lo = 2 * d < count ? values[2 * d] : 0u;
    const uint32_t hi = 2 * d + 1 < count ? values[2 * d + 1] : 0u;
    (void)w.emit(lo | (hi << 16));
  }
}

template <typename Emit>
MemStatus dry(Emit&& emit) {
  uint32_t space[cmd::kMfxAvcDirectmodeStateLength + 8];
  IntelMemCommandWriter probe{ArrayView<uint32_t>(space)};
  return emit(probe);
}

}  // namespace

// ---------------------------------------------------------------- FQM

bool gen8_avc_fqm(const Gen8AvcScalingLists& lists, Gen8AvcFqm* out) {
  if (out == nullptr) [[unlikely]] return false;
  Gen8AvcFqm f;
  for (uint32_t type = 0; type < 2; ++type)
    for (uint32_t c = 0; c < 3; ++c)
      if (!transpose_reciprocals<4>(lists.list4x4[type * 3 + c], &f.table4x4[type][c * 16])) [[unlikely]] return false;
  for (uint32_t k = 0; k < 2; ++k)
    if (!transpose_reciprocals<8>(lists.list8x8[k], f.table8x8[k])) [[unlikely]] return false;
  *out = f;
  return true;
}

MemStatus gen8_mfx_avc_fqm(IntelMemCommandWriter& w, const Gen8AvcFqm& fqm) {
  if (!w.room(4u * cmd::kMfxFqmStateLength)) [[unlikely]] return MemStatus::NoSpace;
  emit_fqm(w, 0, fqm.table4x4[0], 48);
  emit_fqm(w, 1, fqm.table4x4[1], 48);
  emit_fqm(w, 2, fqm.table8x8[0], 64);
  emit_fqm(w, 3, fqm.table8x8[1], 64);
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- PAK insert

uint32_t gen8_pak_insert_dwords(const Gen8PakInsert& i) {
  const uint64_t payload = (uint64_t{i.bits} + 31) / 32;
  if (i.bits == 0 || payload > kMaxInsertDwords || i.data.size() * 8 < i.bits || i.data_byte_offset > 3 || i.skip_emulation_bytes > 15) [[unlikely]]
    return 0;
  return static_cast<uint32_t>(payload) + 2;
}

MemStatus gen8_mfx_pak_insert_object(IntelMemCommandWriter& w, const Gen8PakInsert& i) {
  const uint32_t dwords = gen8_pak_insert_dwords(i);
  if (dwords == 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t payload = dwords - 2;
  const uint32_t last_bits = i.bits - 32 * (payload - 1);   // 1 to 32
  (void)w.emit(cmd::kMfxPakInsertObject | payload);
  (void)w.emit((uint32_t{i.data_byte_offset} << 16) | (uint32_t{i.header_length_excluded} << 15) | (uint32_t{i.slice_header} << 14) |
               (last_bits << 8) | (uint32_t{i.skip_emulation_bytes} << 4) | (uint32_t{i.emulation} << 3) | (uint32_t{i.last_header} << 2) |
               (uint32_t{i.end_of_slice} << 1) | uint32_t{i.bitstream_start_reset});
  for (uint32_t d = 0; d < payload; ++d) {
    uint32_t value = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      uint8_t byte = 0;
      (void)i.data.try_get(uint64_t{d} * 4 + b, &byte);   // past the data: the last dword's padding
      value |= uint32_t{byte} << (8 * b);
    }
    (void)w.emit(value);
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- PAK object

uint32_t gen8_avc_pak_expand_mvs(Gen8AvcInterShape shape, ArrayView<uint32_t> mvs) {
  if (mvs.size() < 32) [[unlikely]] return 0;
  if (shape == Gen8AvcInterShape::P8x8Sub) return 32;
  // The 4x4 block each 8x8 block takes its L0 / L1 pair from (luma4x4BlkIdx: 8x8 block n starts at 4x4 block 4n).
  uint32_t from[4] = {0, 4, 8, 12};
  switch (shape) {
    case Gen8AvcInterShape::P16x16: from[1] = from[2] = from[3] = 0; break;
    case Gen8AvcInterShape::P16x8: from[1] = 0; from[3] = 8; break;
    case Gen8AvcInterShape::P8x16: from[2] = 0; from[3] = 4; break;
    default: break;
  }
  uint32_t pairs[8];
  for (uint32_t n = 0; n < 4; ++n) {
    pairs[2 * n] = mvs[2 * from[n]];
    pairs[2 * n + 1] = mvs[2 * from[n] + 1];
  }
  for (uint32_t k = 0; k < 8; ++k) mvs[k] = pairs[k];
  return 8;
}

namespace {
bool pak_mb_ok(const Gen8AvcPakMacroblock& m) {
  const bool count_ok = m.intra ? m.mv_count == 0 : (m.mv_count == 8 || m.mv_count == 32);
  return count_ok && m.mv_offset < (1u << 29) && (m.vme_type & kPakOwnedBits) == 0 && m.column < 256 && m.row < 256 && m.qp <= 51;
}
}  // namespace

MemStatus gen8_mfc_avc_pak_object(IntelMemCommandWriter& w, const Gen8AvcPakMacroblock& m, bool last) {
  if (!pak_mb_ok(m)) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMfcAvcPakObjectLength)) [[unlikely]] return MemStatus::NoSpace;
  const uint32_t mv_format = m.intra ? 0u : m.mv_count == 32 ? 6u : 4u;
  (void)w.emit(cmd::kMfcAvcPakObject);
  (void)w.emit(m.mv_count * 4);   // bytes: 0, 32 or 128
  (void)w.emit(m.mv_offset);
  (void)w.emit(m.vme_type | (mv_format << 20) | (uint32_t{m.force_dc_cr} << 19) | (uint32_t{m.force_dc_cb} << 18) |
               (uint32_t{m.force_dc_y} << 17) | (uint32_t{m.intra} << 13));
  (void)w.emit((0xffffu << 16) | (m.row << 8) | m.column);   // coded block pattern for Y
  (void)w.emit(0x000f000fu);                                  // coded block pattern for Cb and Cr
  (void)w.emit((last ? 1u << 26 : 0u) | m.qp);
  for (uint32_t mode : m.modes) (void)w.emit(mode);
  (void)w.emit((uint32_t{m.max_size} << 24) | (uint32_t{m.target_size} << 16));
  (void)w.emit(0u);
  return MemStatus::Ok;
}

MemStatus gen8_mi_batch_buffer_start_second_level(IntelMemCommandWriter& w, uint64_t address, bool ppgtt) {
  if (address == 0 || address >= kAddressLimit || (address & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(cmd::kMiBatchBufferStartLength)) [[unlikely]] return MemStatus::NoSpace;
  (void)w.emit(cmd::kMiBatchBufferStart | kSecondLevel | (ppgtt ? kPpgtt : 0u));
  (void)w.emit(static_cast<uint32_t>(address));
  (void)w.emit(static_cast<uint32_t>(address >> 32));
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- picture batch

namespace {

bool frame_only(const Gen8AvcPicture& p) { return p.structure == Gen8AvcStructure::Frame && !p.mb_adaptive_frame_field; }

struct EncodePlan {
  Gen8MfxPipeMode mode;
  Gen8MfxIndirect indirect;
  Gen8MfxPipeBuffers buffers;
  Gen8MfxBspBuffers bsp;
  Gen8AvcFqm fqm;
  Gen8AvcScalingLists lists;
  uint64_t dwords = 0;
};

MemStatus plan_encode(const Gen8AvcEncode& e, EncodePlan* plan) {
  const Gen8AvcPicture& p = e.picture;
  if (!frame_only(p) || e.input_address == 0 || e.reconstructed_address == 0 || e.vme_output.address == 0 || e.coded.address == 0 ||
      e.coded_end == 0 || e.mb_status == 0 || e.lists > 2 || e.slice_batch == 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (e.scaling != nullptr) plan->lists = *e.scaling;
  else gen8_avc_flat_scaling_lists(&plan->lists);
  if (!gen8_avc_fqm(plan->lists, &plan->fqm)) [[unlikely]] return MemStatus::BadArgument;
  plan->mode.standard = Gen8MfxStandard::Avc;
  plan->mode.encode = true;
  plan->mode.post_deblocking_output = e.deblocking;
  plan->mode.pre_deblocking_output = !e.deblocking;
  plan->indirect.mv = e.vme_output;
  plan->indirect.mv_end = e.vme_output_end;
  plan->indirect.pak_bse = e.coded;
  plan->indirect.pak_bse_end = e.coded_end;
  Gen8MfxPipeBuffers& b = plan->buffers;
  b.pre_deblocking.address = e.reconstructed_address;
  b.post_deblocking.address = e.reconstructed_address;
  b.original.address = e.input_address;
  b.intra_row.address = e.intra_row;
  b.deblocking_row.address = e.deblocking_row;
  uint64_t fill = e.reconstructed_address;
  for (uint64_t r : e.references)
    if (r != 0) {
      fill = r;
      break;
    }
  for (uint32_t r = 0; r < 16; ++r) b.references[r] = e.references[r] != 0 ? e.references[r] : fill;
  b.references_mocs = e.references_mocs;
  b.status.address = e.mb_status;
  plan->bsp.bsd_mpc_row.address = e.bsd_mpc_row;
  plan->bsp.mpr_row.address = e.mpr_row;

  MemStatus s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_pipe_mode_select(q, plan->mode); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_surface_state(q, e.input); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_ind_obj_base_addr_state(q, plan->indirect); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_pipe_buf_addr_state(q, plan->buffers); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_bsp_buf_base_addr_state(q, plan->bsp); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_avc_img_state(q, p, &e.img); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_avc_directmode_state(q, e.direct); });
  for (uint32_t list = 0; s == MemStatus::Ok && list < e.lists; ++list)
    s = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_avc_ref_idx_state(q, list, e.ref_list[list]); });
  if (s == MemStatus::Ok) s = dry([&](IntelMemCommandWriter& q) { return gen8_mi_batch_buffer_start_second_level(q, e.slice_batch, e.slice_batch_ppgtt); });
  uint64_t status_dwords = 0;
  if (s == MemStatus::Ok && e.status_address != 0) {
    status_dwords = gen8_video_status_set(Gen8VideoStatusSet::AvcEncode).size() * 4;
    uint32_t space[4 * kGen8VideoStatusRegisterCount];
    IntelMemCommandWriter probe{ArrayView<uint32_t>(space)};
    s = emit_video_status(probe, e.engine, Gen8VideoStatusSet::AvcEncode, e.status_address, e.status_ggtt);
  }
  if (s != MemStatus::Ok) [[unlikely]] return s;
  plan->dwords = 2 * kFlushDwords + cmd::kMfxPipeModeSelectLength + cmd::kMfxSurfaceStateLength + cmd::kMfxIndObjBaseAddrStateLength +
                 cmd::kMfxPipeBufAddrStateLength + cmd::kMfxBspBufBaseAddrStateLength + cmd::kMfxAvcImgStateLength +
                 cmd::kMfxQmStateLength * (p.transform_8x8 ? 4u : 2u) + 4u * cmd::kMfxFqmStateLength + cmd::kMfxAvcDirectmodeStateLength +
                 cmd::kMfxAvcRefIdxStateLength * e.lists + cmd::kMiBatchBufferStartLength + status_dwords;
  return MemStatus::Ok;
}

}  // namespace

uint64_t gen8_mfc_avc_picture_dwords(const Gen8AvcEncode& e) {
  EncodePlan plan;
  return plan_encode(e, &plan) == MemStatus::Ok ? plan.dwords : 0;
}

MemStatus gen8_mfc_avc_picture(IntelMemCommandWriter& w, const Gen8AvcEncode& e) {
  EncodePlan plan;
  const MemStatus planned = plan_encode(e, &plan);
  if (planned != MemStatus::Ok) [[unlikely]] return planned;
  if (!w.room(plan.dwords)) [[unlikely]] return MemStatus::NoSpace;
  (void)gen8_mfx_flush(w, true);
  (void)gen8_mfx_pipe_mode_select(w, plan.mode);
  (void)gen8_mfx_surface_state(w, e.input);
  (void)gen8_mfx_ind_obj_base_addr_state(w, plan.indirect);
  (void)gen8_mfx_pipe_buf_addr_state(w, plan.buffers);
  (void)gen8_mfx_bsp_buf_base_addr_state(w, plan.bsp);
  (void)gen8_mfx_avc_img_state(w, e.picture, &e.img);
  (void)gen8_mfx_avc_qm(w, plan.lists, e.picture.transform_8x8);
  (void)gen8_mfx_avc_fqm(w, plan.fqm);
  (void)gen8_mfx_avc_directmode_state(w, e.direct);
  for (uint32_t list = 0; list < e.lists; ++list) (void)gen8_mfx_avc_ref_idx_state(w, list, e.ref_list[list]);
  (void)gen8_mi_batch_buffer_start_second_level(w, e.slice_batch, e.slice_batch_ppgtt);
  (void)gen8_mfx_flush(w, false);
  if (e.status_address != 0) (void)emit_video_status(w, e.engine, Gen8VideoStatusSet::AvcEncode, e.status_address, e.status_ggtt);
  return w.ok() ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------- slice batch

namespace {

MemStatus check_slices(const Gen8AvcPicture& p, ArrayView<const Gen8AvcPakSlice> slices, uint64_t* dwords) {
  if (!frame_only(p) || slices.empty() || p.width_mbs - 1 >= kGen8MfxMaxMbs || p.height_mbs - 1 >= kGen8MfxMaxMbs) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t total = p.width_mbs * p.height_mbs;
  uint64_t count = 1;   // MI_BATCH_BUFFER_END
  uint32_t expected_first = 0;
  for (uint64_t i = 0; i < slices.size(); ++i) {
    const Gen8AvcPakSlice& s = slices[i];
    const uint64_t mbs = s.macroblocks.size();
    if (s.slice.first_mb_in_slice != expected_first || mbs == 0 || mbs > total - expected_first) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t end = expected_first + static_cast<uint32_t>(mbs);
    const bool last = i + 1 == slices.size();
    if (last && end != total) [[unlikely]] return MemStatus::BadArgument;
    const Gen8AvcPosition next = last ? Gen8AvcPosition{0, p.height_mbs} : gen8_avc_slice_position(p, end);
    MemStatus st = dry([&](IntelMemCommandWriter& q) { return gen8_mfx_avc_slice_state(q, p, s.slice, next, last, &s.encode); });
    if (st != MemStatus::Ok) [[unlikely]] return st;
    count += cmd::kMfxAvcSliceStateLength;
    for (const Gen8PakInsert& h : s.headers) {
      const uint32_t n = gen8_pak_insert_dwords(h);
      if (n == 0) [[unlikely]] return MemStatus::BadArgument;
      count += n;
    }
    if (s.tail.bits != 0) {
      const uint32_t n = gen8_pak_insert_dwords(s.tail);
      if (n == 0) [[unlikely]] return MemStatus::BadArgument;
      count += n;
    }
    // The macroblocks, consecutive from the slice's first in raster order.
    for (uint64_t k = 0; k < mbs; ++k) {
      const Gen8AvcPakMacroblock& m = s.macroblocks[k];
      const uint32_t index = expected_first + static_cast<uint32_t>(k);
      if (!pak_mb_ok(m) || m.column != index % p.width_mbs || m.row != index / p.width_mbs) [[unlikely]] return MemStatus::BadArgument;
    }
    count += mbs * cmd::kMfcAvcPakObjectLength;
    expected_first = end;
  }
  *dwords = count;
  return MemStatus::Ok;
}

}  // namespace

uint64_t gen8_mfc_avc_slices_dwords(const Gen8AvcPicture& p, ArrayView<const Gen8AvcPakSlice> slices) {
  uint64_t dwords = 0;
  return check_slices(p, slices, &dwords) == MemStatus::Ok ? dwords : 0;
}

MemStatus gen8_mfc_avc_slices(IntelMemCommandWriter& w, const Gen8AvcPicture& p, ArrayView<const Gen8AvcPakSlice> slices) {
  uint64_t dwords = 0;
  const MemStatus checked = check_slices(p, slices, &dwords);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  if (!w.room(dwords)) [[unlikely]] return MemStatus::NoSpace;
  for (uint64_t i = 0; i < slices.size(); ++i) {
    const Gen8AvcPakSlice& s = slices[i];
    const bool last = i + 1 == slices.size();
    const uint32_t end = s.slice.first_mb_in_slice + static_cast<uint32_t>(s.macroblocks.size());
    const Gen8AvcPosition next = last ? Gen8AvcPosition{0, p.height_mbs} : gen8_avc_slice_position(p, end);
    (void)gen8_mfx_avc_slice_state(w, p, s.slice, next, last, &s.encode);
    for (const Gen8PakInsert& h : s.headers) (void)gen8_mfx_pak_insert_object(w, h);
    for (uint64_t k = 0; k < s.macroblocks.size(); ++k) (void)gen8_mfc_avc_pak_object(w, s.macroblocks[k], k + 1 == s.macroblocks.size());
    if (s.tail.bits != 0) (void)gen8_mfx_pak_insert_object(w, s.tail);
  }
  (void)w.emit(cmd::kMiBatchBufferEnd);
  return w.ok() ? MemStatus::Ok : MemStatus::NoSpace;
}

}  // namespace hardware::intel_gen8
