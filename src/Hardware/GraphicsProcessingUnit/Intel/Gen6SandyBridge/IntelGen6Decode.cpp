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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Decode.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

bool MfxDecodeTarget::any_reference() const {
  bool any = false;
  for (uint64_t r : references) any |= r != 0;
  return any;
}

namespace {

// Runs the steps of a batch in order, stopping at the first failure; finish() ends the batch and reports the dwords.
class BatchBuilder {
 public:
  explicit BatchBuilder(ArrayView<uint32_t> space) : w_(space) {}
  IntelMemCommandWriter& w() { return w_; }
  bool step(MemStatus status) {
    if (status_ == MemStatus::Ok) status_ = status;
    return status_ == MemStatus::Ok;
  }
  bool ok() const { return status_ == MemStatus::Ok; }
  void fail(MemStatus status) { step(status); }
  MemStatus finish(uint32_t* dwords) {
    if (ok()) step(emit_batch_end(w_));
    *dwords = ok() ? static_cast<uint32_t>(w_.count()) : 0u;
    return status_;
  }

 private:
  IntelMemCommandWriter w_;
  MemStatus status_ = MemStatus::Ok;
};

MfxPipeBuffers decode_buffers(const MfxDecodeTarget& t, bool post_deblocking, bool intra_and_deblock) {
  MfxPipeBuffers b;
  (post_deblocking ? b.post_deblocking : b.pre_deblocking) = t.surface.address;
  if (intra_and_deblock) b.intra_row_store = t.intra_row_store;
  b.deblocking_row_store = t.deblocking_row_store;
  for (uint32_t i = 0; i < mfx::kFrameStores; ++i) b.references[i] = t.references[i];
  return b;
}

// The common head of 3.1 (steps 1 to 5).
void emit_head(BatchBuilder& b, const MfxDecodeTarget& t, MfxCodec codec, bool post, const MfxPipeBuffers& buffers, uint64_t mpr,
               uint64_t bitplane) {
  MfxPipeMode mode;
  mode.codec = codec;
  mode.pre_deblocking_output = !post;
  mode.post_deblocking_output = post;
  b.step(emit_mfx_flush(b.w())) && b.step(emit_mfx_pipe_mode_select(b.w(), mode)) &&
      b.step(emit_mfx_surface_state(b.w(), t.surface)) && b.step(emit_mfx_pipe_buf_addr_state(b.w(), buffers)) &&
      b.step(emit_mfx_bsp_buf_base_addr_state(b.w(), t.bsd_mpc_row_store, mpr, bitplane));
}

// ---------------------------------------------------------------- AVC

// The 32 bytes of one reference list for the engine: entries beyond the active count unused, entries naming an empty slot moved to
// the "in no slot" form (3.3).
bool avc_list_bytes(const AvcSlice& s, uint32_t list, uint32_t count, const MfxDecodeTarget& t, uint8_t (&out)[mfx::kRefListEntries]) {
  for (uint32_t i = 0; i < mfx::kRefListEntries; ++i) {
    AvcRefEntry e = s.ref_list[list][i];
    if (i >= count) e.present = false;
    if (e.present && e.slot && (*e.slot >= mfx::kFrameStores || t.references[*e.slot] == 0)) {
      if (*e.slot >= mfx::kFrameStores) [[unlikely]] return false;
      e.slot = Optional<uint32_t>();
    }
    if (!avc_ref_entry_byte(e, &out[i])) [[unlikely]] return false;
  }
  return true;
}

void emit_avc_slice(BatchBuilder& b, const AvcDecodeJob& job, const AvcSlice& s, const AvcSlice* next, bool zero_refs) {
  const uint32_t lists = zero_refs ? 0u : avc_ref_lists(s);
  const uint32_t counts[2] = {s.num_ref_idx_l0, s.num_ref_idx_l1};
  for (uint32_t list = 0; list < lists && b.ok(); ++list) {
    uint8_t bytes[mfx::kRefListEntries];
    if (!avc_list_bytes(s, list, counts[list], job.target, bytes)) [[unlikely]] {
      b.fail(MemStatus::BadArgument);
      return;
    }
    b.step(emit_mfx_avc_ref_idx_state(b.w(), list, bytes));
  }
  const uint32_t weights = zero_refs ? 0u : avc_weight_lists(s);
  for (uint32_t list = 0; list < weights && b.ok(); ++list) b.step(emit_mfx_avc_weightoffset_state(b.w(), list, s.weights[list]));
  b.step(emit_mfx_avc_slice_state(b.w(), job.picture, s, next, zero_refs)) && b.step(emit_mfd_avc_bsd_object(b.w(), s));
}

}  // namespace

bool avc_post_deblocking(const AvcDecodeJob& job) {
  bool post = false;
  for (const AvcSliceBuffer& buffer : job.buffers)
    for (const AvcSlice& s : buffer.slices) post |= s.disable_deblocking_filter_idc != 1;
  return post;
}

MemStatus build_avc_decode_batch(const AvcDecodeJob& job, ArrayView<uint32_t> space, uint32_t* dwords) {
  *dwords = 0;
  const MfxDecodeTarget& t = job.target;
  uint32_t slices = 0;
  for (const AvcSliceBuffer& buffer : job.buffers) slices += static_cast<uint32_t>(buffer.slices.size());
  const bool scratch_ok = t.intra_row_store != 0 && t.deblocking_row_store != 0 && t.bsd_mpc_row_store != 0 && t.mpr_row_store != 0;
  if (slices == 0 || !scratch_ok || (job.picture.scaling_matrices && job.scaling == nullptr) || !avc_picture_valid(job.picture))
      [[unlikely]]
    return MemStatus::BadArgument;
  if (!mfx_surface_valid(t.surface) || t.surface.width > job.picture.width_mbs * 16u ||
      t.surface.height > job.picture.height_mbs * 16u) [[unlikely]]
    return MemStatus::BadArgument;

  BatchBuilder b(space);
  const bool post = avc_post_deblocking(job);
  emit_head(b, t, MfxCodec::Avc, post, decode_buffers(t, post, true), t.mpr_row_store, 0);
  b.step(emit_mfx_avc_img_state(b.w(), job.picture));
  if (job.picture.scaling_matrices) b.step(emit_mfx_avc_qm_state(b.w(), *job.scaling, job.picture.transform_8x8));
  b.step(emit_mfx_avc_directmode_state(b.w(), job.direct));

  const bool zero_refs = !t.any_reference();
  bool first = true;
  for (uint32_t bi = 0; bi < job.buffers.size() && b.ok(); ++bi) {
    const AvcSliceBuffer& buffer = job.buffers[bi];
    if (buffer.slices.size() == 0) continue;
    b.step(emit_mfx_ind_obj_base_decode(b.w(), buffer.address));
    for (uint32_t si = 0; si < buffer.slices.size() && b.ok(); ++si) {
      const AvcSlice& s = buffer.slices[si];
      // The next slice of the picture: in this buffer, or the first of a later non-empty buffer.
      const AvcSlice* next = nullptr;
      if (si + 1u < buffer.slices.size()) next = &buffer.slices[si + 1u];
      for (uint32_t later = bi + 1u; next == nullptr && later < job.buffers.size(); ++later)
        if (job.buffers[later].slices.size() != 0) next = &job.buffers[later].slices[0];
      if (first && s.first_mb_in_slice != 0) b.step(emit_avc_phantom_slice_first(b.w(), job.picture, s));
      first = false;
      emit_avc_slice(b, job, s, next, zero_refs);
    }
  }
  b.step(emit_avc_phantom_slice_last(b.w(), job.picture));
  return b.finish(dwords);
}

// ---------------------------------------------------------------- MPEG-2

MemStatus build_mpeg2_decode_batch(const Mpeg2DecodeJob& job, ArrayView<uint32_t> space, uint32_t* dwords) {
  *dwords = 0;
  const MfxDecodeTarget& t = job.target;
  const Mpeg2Picture& pic = job.picture;
  uint32_t slices = 0;
  bool beyond = false;   // 3.5: positions given in frame rows for a field picture
  for (const Mpeg2SliceBuffer& buffer : job.buffers) {
    slices += static_cast<uint32_t>(buffer.slices.size());
    for (const Mpeg2Slice& s : buffer.slices) beyond |= pic.field() && s.vertical_position >= pic.picture_height_mbs();
  }
  if (slices == 0 || t.bsd_mpc_row_store == 0 || !mfx_surface_valid(t.surface) || t.surface.width > pic.width_mbs * 16u ||
      t.surface.height > pic.height_mbs * 16u) [[unlikely]]
    return MemStatus::BadArgument;

  BatchBuilder b(space);
  MfxDecodeTarget plain = t;   // MPEG-2 uses neither the intra nor the deblocking row store (3.2)
  plain.intra_row_store = 0;
  plain.deblocking_row_store = 0;
  emit_head(b, plain, MfxCodec::Mpeg2, false, decode_buffers(plain, false, false), 0, 0);
  b.step(emit_mfx_mpeg2_pic_state(b.w(), pic));
  if (job.intra_matrix != nullptr) b.step(emit_mfx_mpeg2_qm_state(b.w(), 0, *job.intra_matrix));
  if (job.non_intra_matrix != nullptr) b.step(emit_mfx_mpeg2_qm_state(b.w(), 1, *job.non_intra_matrix));

  auto fixed = [&](const Mpeg2Slice& s) {
    Mpeg2Slice copy = s;
    if (beyond) copy.vertical_position /= 2u;
    return copy;
  };
  for (uint32_t bi = 0; bi < job.buffers.size() && b.ok(); ++bi) {
    const Mpeg2SliceBuffer& buffer = job.buffers[bi];
    if (buffer.slices.size() == 0) continue;
    b.step(emit_mfx_ind_obj_base_decode(b.w(), buffer.address));
    for (uint32_t si = 0; si < buffer.slices.size() && b.ok(); ++si) {
      const Mpeg2Slice s = fixed(buffer.slices[si]);
      Mpeg2Slice next;
      bool has_next = false;
      if (si + 1u < buffer.slices.size()) {
        next = fixed(buffer.slices[si + 1u]);
        has_next = true;
      }
      for (uint32_t later = bi + 1u; !has_next && later < job.buffers.size(); ++later)
        if (job.buffers[later].slices.size() != 0) {
          next = fixed(job.buffers[later].slices[0]);
          has_next = true;
        }
      b.step(emit_mfd_mpeg2_bsd_object(b.w(), pic, s, has_next ? &next : nullptr));
    }
  }
  return b.finish(dwords);
}

// ---------------------------------------------------------------- VC-1

MemStatus build_vc1_decode_batch(const Vc1DecodeJob& job, ArrayView<uint32_t> space, uint32_t* dwords) {
  *dwords = 0;
  const MfxDecodeTarget& t = job.target;
  const Vc1Picture& pic = job.picture;
  if (pic.frame_coding_mode != 0) [[unlikely]] return MemStatus::Unsupported;
  uint32_t slices = 0;
  for (const Vc1SliceBuffer& buffer : job.buffers) slices += static_cast<uint32_t>(buffer.slices.size());
  const bool skipped = pic.type == Vc1PictureType::Skipped;
  const bool needs_bitplane = skipped || pic.bitplane_present;
  const bool writes_mv = pic.type == Vc1PictureType::P || skipped;
  const bool reads_mv = pic.type == Vc1PictureType::B && pic.backward_reference_is_p;
  if (slices == 0 || t.bsd_mpc_row_store == 0 || (pic.loop_filter && t.deblocking_row_store == 0) ||
      (needs_bitplane && job.bitplane == 0) || (writes_mv && job.direct_mv_write == 0) || (reads_mv && job.direct_mv_read == 0) ||
      !mfx_surface_valid(t.surface) || t.surface.width > pic.width_mbs * 16u || t.surface.height > pic.height_mbs * 16u) [[unlikely]]
    return MemStatus::BadArgument;

  BatchBuilder b(space);
  MfxDecodeTarget plain = t;
  plain.intra_row_store = 0;   // not used by VC-1 (3.2)
  emit_head(b, plain, MfxCodec::Vc1, pic.loop_filter, decode_buffers(plain, pic.loop_filter, false), 0,
            needs_bitplane ? job.bitplane : 0);
  b.step(emit_mfx_vc1_pic_state(b.w(), pic)) && b.step(emit_mfx_vc1_pred_pipe_state(b.w(), pic)) &&
      b.step(emit_mfx_vc1_directmode_state(b.w(), writes_mv ? job.direct_mv_write : 0, reads_mv ? job.direct_mv_read : 0));

  for (uint32_t bi = 0; bi < job.buffers.size() && b.ok(); ++bi) {
    const Vc1SliceBuffer& buffer = job.buffers[bi];
    if (buffer.slices.size() == 0) continue;
    b.step(emit_mfx_ind_obj_base_decode(b.w(), buffer.address));
    for (uint32_t si = 0; si < buffer.slices.size() && b.ok(); ++si) {
      uint32_t next_row = pic.height_mbs;
      bool found = false;
      if (si + 1u < buffer.slices.size()) {
        next_row = buffer.slices[si + 1u].vertical_position;
        found = true;
      }
      for (uint32_t later = bi + 1u; !found && later < job.buffers.size(); ++later)
        if (job.buffers[later].slices.size() != 0) {
          next_row = job.buffers[later].slices[0].vertical_position;
          found = true;
        }
      if (next_row > pic.height_mbs) [[unlikely]] {
        b.fail(MemStatus::BadArgument);
        break;
      }
      b.step(emit_mfd_vc1_bsd_object(b.w(), buffer.slices[si], next_row));
    }
  }
  return b.finish(dwords);
}

}  // namespace hardware::intel_gen6
