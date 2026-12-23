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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeTasks.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_video::encode {

const char* encode_status_name(EncodeStatus status) {
  switch (status) {
    case EncodeStatus::Ok: return "ok";
    case EncodeStatus::NoSpace: return "no space for the task";
    case EncodeStatus::BadHandle: return "bad stream handle";
    case EncodeStatus::BadFirmware: return "encoder firmware not supported";
    case EncodeStatus::BadValue: return "bad encode parameter";
  }
  return "unknown";
}

bool vce_dual_pipe(Chip chip) {
  switch (chip) {
    case Chip::Tonga:
    case Chip::Fiji:
    case Chip::Carrizo:
    case Chip::Polaris10:
    case Chip::Vega10:
    case Chip::Vega12:
    case Chip::Vega20:
      return true;
    default:
      return false;
  }
}

namespace {

constexpr bool alignable16(uint32_t v) { return v <= 0xFFFFFFF0u; }

EncodeStatus vce_check(const VcePacketContext& ctx, uint32_t handle) {
  if (ctx.firmware_major < kVceMinimumFirmwareMajor) [[unlikely]] return EncodeStatus::BadFirmware;
  if (handle == 0) [[unlikely]] return EncodeStatus::BadHandle;
  return EncodeStatus::Ok;
}

EncodeStatus done(const DwordWriter& w) { return w.ok() ? EncodeStatus::Ok : EncodeStatus::NoSpace; }

// Session and task info, the two packets that open every VCE task.
bool vce_open(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, VceTaskOperation op, uint32_t feedback_index) {
  VceSession session;
  session.stream_handle = handle;
  VceTaskInfo info;
  info.task_operation = static_cast<uint32_t>(op);
  info.feedback_index = feedback_index;
  return emit(w, session, ctx) && emit(w, info, ctx);
}

bool vce_config(DwordWriter& w, const VcePacketContext& ctx, const VceConfig& c) {
  return emit(w, c.rate_control, ctx) && emit(w, c.extension, ctx) && emit(w, c.motion_estimation, ctx) && emit(w, c.rdo, ctx) &&
         emit(w, c.pic_control, ctx);
}

}  // namespace

EncodeStatus vce_create_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceCreate& create, const VceConfig& config,
                             const VceFeedbackBuffer& feedback) {
  if (EncodeStatus s = vce_check(ctx, handle); s != EncodeStatus::Ok) [[unlikely]] return s;
  if (create.width == 0 || create.height == 0 || !alignable16(create.width) || !alignable16(create.height) ||
      !alignable16(create.luma_rows) || feedback.feedback_address == 0) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (!vce_open(w, ctx, handle, VceTaskOperation::Create, 0) || !emit(w, create, ctx) || !vce_config(w, ctx, config) ||
      !emit(w, feedback, ctx)) [[unlikely]] {
    return EncodeStatus::NoSpace;
  }
  return done(w);
}

EncodeStatus vce_config_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceConfig& config) {
  if (EncodeStatus s = vce_check(ctx, handle); s != EncodeStatus::Ok) [[unlikely]] return s;
  if (!vce_open(w, ctx, handle, VceTaskOperation::Config, kVceConfigFeedbackIndex) || !vce_config(w, ctx, config)) [[unlikely]] {
    return EncodeStatus::NoSpace;
  }
  return done(w);
}

EncodeStatus vce_encode_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceEncodeTask& task) {
  if (EncodeStatus s = vce_check(ctx, handle); s != EncodeStatus::Ok) [[unlikely]] return s;
  const VceEncode& e = task.encode;
  if (task.bitstream.bitstream_size == 0 || task.bitstream.bitstream_size != e.bitstream_size || task.context.context_address == 0 ||
      task.bitstream.bitstream_address == 0 || task.feedback.feedback_address == 0 || e.luma_address == 0 || e.chroma_address == 0 ||
      !alignable16(e.luma_rows)) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  bool ok = vce_open(w, ctx, handle, VceTaskOperation::Encode, task.feedback_index) && emit(w, task.context, ctx) &&
            emit(w, task.bitstream, ctx);
  if (ok && task.dual_pipe) ok = emit(w, VceAuxBuffer{}, ctx);
  ok = ok && emit(w, e, ctx) && emit(w, task.feedback, ctx);
  if (!ok) [[unlikely]] return EncodeStatus::NoSpace;
  return done(w);
}

EncodeStatus vce_destroy_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceFeedbackBuffer& feedback) {
  if (EncodeStatus s = vce_check(ctx, handle); s != EncodeStatus::Ok) [[unlikely]] return s;
  if (feedback.feedback_address == 0) [[unlikely]] return EncodeStatus::BadValue;
  if (!vce_open(w, ctx, handle, VceTaskOperation::Destroy, 0) || !emit(w, feedback, ctx) || !emit(w, VceDestroy{}, ctx)) [[unlikely]] {
    return EncodeStatus::NoSpace;
  }
  return done(w);
}

// --- UVD-ENC

namespace {

// Session info then task info; `task_start` receives the task-info packet's first dword.
bool uvd_open(DwordWriter& w, const UvdEncTaskHeader& h, uint64_t* task_start) {
  if (!emit(w, h.session)) [[unlikely]] return false;
  *task_start = w.position();
  return emit(w, h.task);
}

// Task info dword 2: the bytes from the task-info packet to the end of the task.
EncodeStatus uvd_close(DwordWriter& w, uint64_t task_start) {
  if (!w.ok()) [[unlikely]] return EncodeStatus::NoSpace;
  if (!w.patch(task_start + 2, uint32_t((w.position() - task_start) * 4u))) [[unlikely]] return EncodeStatus::NoSpace;
  return EncodeStatus::Ok;
}

bool layer_select(DwordWriter& w, uint32_t index) {
  UvdEncLayerSelect select;
  select.temporal_layer_index = index;
  return emit(w, select);
}

}  // namespace

EncodeStatus uvd_enc_begin_task(DwordWriter& w, const UvdEncBegin& b) {
  const UvdEncLayerControl& lc = b.layer_control;
  if (b.header.session.session_address == 0 || lc.num_temporal_layers == 0 || lc.num_temporal_layers > lc.max_num_temporal_layers ||
      b.layers.size() != lc.num_temporal_layers) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  uint64_t start = 0;
  bool ok = uvd_open(w, b.header, &start) && emit(w, UvdEncOpInit{}) && emit(w, b.session_init) && emit(w, b.slice_control) &&
            emit(w, b.spec_misc) && emit(w, b.deblocking) && emit(w, lc) && emit(w, b.rc_session_init) && emit(w, b.quality);
  for (uint32_t i = 0; ok && i < lc.num_temporal_layers; ++i) {
    const UvdEncLayer& layer = b.layers[i];
    ok = layer_select(w, i) && emit(w, layer.rc_layer_init) && layer_select(w, i) && emit(w, layer.rc_per_pic);
  }
  ok = ok && emit(w, UvdEncOpInitRc{}) && emit(w, UvdEncOpInitRcVbv{});
  if (!ok) [[unlikely]] return EncodeStatus::NoSpace;
  return uvd_close(w, start);
}

EncodeStatus uvd_enc_encode_task(DwordWriter& w, const UvdEncPicture& p) {
  const bool rate_change = p.need_rate_control || p.need_rc_per_pic;
  const uint32_t pictures = p.context.num_reconstructed_pictures;
  const uint32_t reference = p.params.reference_picture_index;
  const bool preset_ok = p.preset == kRencUvdIbOpSetSpeedEncodingMode || p.preset == kRencUvdIbOpSetBalanceEncodingMode ||
                         p.preset == kRencUvdIbOpSetQualityEncodingMode;
  if (p.header.session.session_address == 0 || p.params.luma_address == 0 || p.params.chroma_address == 0 ||
      p.context.context_address == 0 || p.bitstream.bitstream_address == 0 || p.feedback.feedback_address == 0) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (p.num_temporal_layers == 0 || p.temporal_layer_index >= p.num_temporal_layers ||
      (rate_change && p.layers.size() != p.num_temporal_layers)) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (pictures == 0 || pictures > kRencUvdMaxNumReconstructedPictures || p.params.reconstructed_picture_index >= pictures ||
      (reference != 0xFFFFFFFFu && reference >= pictures) || !preset_ok) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (p.bitstream.video_bitstream_buffer_size == 0 ||
      p.bitstream.video_bitstream_data_offset >= p.bitstream.video_bitstream_buffer_size) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  uint64_t start = 0;
  bool ok = uvd_open(w, p.header, &start);
  for (uint32_t i = 0; ok && rate_change && i < p.num_temporal_layers; ++i) {
    const UvdEncLayer& layer = p.layers[i];
    ok = layer_select(w, i);
    if (ok && p.need_rate_control) ok = emit(w, layer.rc_layer_init);
    if (ok && p.need_rc_per_pic) ok = emit(w, layer.rc_per_pic);
  }
  UvdEncOpPreset preset;
  preset.command = p.preset;
  ok = ok && layer_select(w, p.temporal_layer_index) && emit(w, p.slice_header) && emit(w, p.params) && emit(w, p.context) &&
       emit(w, p.bitstream) && emit(w, p.feedback) && emit(w, p.intra_refresh) && emit(w, preset) && emit(w, UvdEncOpEnc{});
  if (!ok) [[unlikely]] return EncodeStatus::NoSpace;
  return uvd_close(w, start);
}

EncodeStatus uvd_enc_destroy_task(DwordWriter& w, const UvdEncTaskHeader& header) {
  if (header.session.session_address == 0) [[unlikely]] return EncodeStatus::BadValue;
  uint64_t start = 0;
  if (!uvd_open(w, header, &start) || !emit(w, UvdEncOpClose{})) [[unlikely]] return EncodeStatus::NoSpace;
  return uvd_close(w, start);
}

// --- Feedback

FeedbackStatus read_vce_feedback(ConstByteView feedback, uint64_t bitstream_buffer_bytes, EncodeFeedback* out) {
  ByteReader r(feedback);
  uint32_t dw[kVceFeedbackBytes / 4];
  for (uint32_t& d : dw) d = r.le32();
  if (!r.ok()) [[unlikely]] return FeedbackStatus::Truncated;
  if (dw[1] == 0) return FeedbackStatus::Pending;
  if (dw[9] > dw[4]) [[unlikely]] return FeedbackStatus::Malformed;
  const uint32_t bytes = dw[4] - dw[9];
  if (bitstream_buffer_bytes != 0 && bytes > bitstream_buffer_bytes) [[unlikely]] return FeedbackStatus::Malformed;
  EncodeFeedback f;
  f.bitstream_bytes = bytes;
  *out = f;
  return FeedbackStatus::Ready;
}

FeedbackStatus read_uvd_enc_feedback(ConstByteView feedback, uint64_t bitstream_buffer_bytes, EncodeFeedback* out) {
  ByteReader r(feedback);
  r.le32();                                    // task_id
  r.le32();                                    // first_in_task
  r.le32();                                    // last_in_task
  const uint32_t status = r.le32();
  const uint32_t has_bitstream = r.le32();
  const uint32_t offset = r.le32();
  const uint32_t size = r.le32();
  const uint32_t filler_enabled = r.le32();
  const uint32_t filler = r.le32();
  const uint32_t extra = r.le32();
  if (!r.ok()) [[unlikely]] return FeedbackStatus::Truncated;
  EncodeFeedback f;
  f.status = status;
  if (status == kRencUvdFeedbackStatusNotEncoded) [[unlikely]] {
    *out = f;
    return FeedbackStatus::NotEncoded;
  }
  if (status != kRencUvdFeedbackStatusOk) [[unlikely]] {
    *out = f;
    return FeedbackStatus::Failed;
  }
  if (has_bitstream != 0) {
    if (extra > size) [[unlikely]] return FeedbackStatus::Malformed;
    const uint32_t bytes = size - extra;
    if (bitstream_buffer_bytes != 0 && (offset > bitstream_buffer_bytes || bytes > bitstream_buffer_bytes - offset)) [[unlikely]] {
      return FeedbackStatus::Malformed;
    }
    f.bitstream_offset = offset;
    f.bitstream_bytes = bytes;
  }
  f.filler_bytes = filler_enabled != 0 ? filler : 0;
  *out = f;
  return FeedbackStatus::Ready;
}

}  // namespace hardware::amd_video::encode
