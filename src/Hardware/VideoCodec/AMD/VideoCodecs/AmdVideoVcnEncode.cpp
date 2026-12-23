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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncode.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_video::encode {

bool vcn_encode_generation(VcnModel model, VcnEncodeGeneration* out) {
  switch (model) {
    case VcnModel::Vcn10: *out = VcnEncodeGeneration::Vcn1; return true;
    case VcnModel::Vcn20:
    case VcnModel::Vcn25: *out = VcnEncodeGeneration::Vcn2; return true;
    case VcnModel::Vcn30: *out = VcnEncodeGeneration::Vcn3; return true;
    case VcnModel::Vcn40:
    case VcnModel::Vcn403:
    case VcnModel::Vcn405: *out = VcnEncodeGeneration::Vcn4; return true;
    case VcnModel::Vcn50:
    case VcnModel::Vcn501:
    case VcnModel::Vcn502: *out = VcnEncodeGeneration::Vcn5; return true;
    case VcnModel::None: break;
  }
  return false;
}

namespace {

// GPU virtual addresses on VCN are 48 bits wide.
constexpr bool address_ok(uint64_t address) { return address != 0 && (address >> 48) == 0; }
constexpr bool optional_address_ok(uint64_t address) { return (address >> 48) == 0; }

bool stream_ok(const VcnEncStream& s) {
  const uint8_t gen = static_cast<uint8_t>(s.context.generation);
  if (gen < 1 || gen > 5) [[unlikely]] return false;
  const uint32_t standard = s.context.standard;
  if (standard > kRencodeEncodeStandardAv1) [[unlikely]] return false;
  if (standard == kRencodeEncodeStandardAv1 && gen < 4) [[unlikely]] return false;
  return true;
}

bool at_least(const VcnEncStream& s, VcnEncodeGeneration g) { return s.context.generation >= g; }

// The unified-queue wrapper (VCN 4+) and the session/task-info pair that open every task.
struct TaskWriter {
  DwordWriter& w;
  const VcnEncStream& stream;
  UnifiedIb unified;
  uint64_t task_start = 0;

  bool open(const VcnEncTaskHeader& h) {
    if (vcn_encode_unified(stream.context.generation)) unified = begin_unified_ib(w, UnifiedEngine::Encode, stream.signature);
    if (!emit(w, h.session, stream.context)) [[unlikely]] return false;
    task_start = w.position();
    return emit(w, h.task, stream.context);
  }
  // Task info dword 2: the bytes from the task-info packet to the end of the task; then the engine-info size and checksum.
  EncodeStatus close() {
    if (!w.ok()) [[unlikely]] return EncodeStatus::NoSpace;
    if (!w.patch(task_start + 2, uint32_t((w.position() - task_start) * 4u))) [[unlikely]] return EncodeStatus::NoSpace;
    if (vcn_encode_unified(stream.context.generation) && !finish_unified_ib(w, unified)) [[unlikely]] return EncodeStatus::NoSpace;
    return EncodeStatus::Ok;
  }
  template <typename Packet>
  bool put(const Packet& p) {
    return emit(w, p, stream.context);
  }
  bool layer_select(uint32_t index) {
    VcnEncLayerSelect select;
    select.temporal_layer_index = index;
    return put(select);
  }
  bool rc_per_pic(const VcnEncLayer& layer) {
    if (stream.rc_form == VcnRcPerPicForm::Extended && !at_least(stream, VcnEncodeGeneration::Vcn5)) return put(layer.rc_per_pic_ex);
    return put(layer.rc_per_pic);
  }
};

}  // namespace

EncodeStatus vcn_encode_begin_task(DwordWriter& w, const VcnEncStream& stream, const VcnEncBegin& b) {
  const VcnEncLayerControl& lc = b.layer_control;
  if (!stream_ok(stream) || !address_ok(b.header.session.session_address) ||
      b.session_init.encode_standard != stream.context.standard) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (lc.num_temporal_layers == 0 || lc.num_temporal_layers > kRencodeMaxNumTemporalLayers ||
      lc.num_temporal_layers > lc.max_num_temporal_layers || b.layers.size() != lc.num_temporal_layers) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  TaskWriter t{w, stream, {}, 0};
  bool ok = t.open(b.header) && t.put(VcnEncOpInit{}) && t.put(b.session_init) && t.put(lc) && t.put(b.rc_session_init) &&
            t.put(b.latency);
  for (uint32_t i = 0; ok && i < lc.num_temporal_layers; ++i) {
    const VcnEncLayer& layer = b.layers[i];
    ok = t.layer_select(i) && t.put(layer.rc_layer_init) && t.layer_select(i) && t.rc_per_pic(layer);
  }
  ok = ok && t.put(VcnEncOpInitRc{}) && t.put(VcnEncOpInitRcVbv{});
  if (!ok) [[unlikely]] return EncodeStatus::NoSpace;
  return t.close();
}

namespace {

bool context_ok(const VcnEncStream& s, const VcnEncPicture& p) {
  const bool five = at_least(s, VcnEncodeGeneration::Vcn5);
  if ((p.context == nullptr) == (p.context_tier2 == nullptr)) [[unlikely]] return false;
  if (p.context_tier2 != nullptr) {
    if (!five || !optional_address_ok(p.context_tier2->context_address)) [[unlikely]] return false;
    for (uint32_t i = 0; i < kRencodeMaxNumReconstructedPictures; ++i) {
      if (!optional_address_ok(p.context_tier2->reconstructed_pictures_luma_address[i]) ||
          !optional_address_ok(p.context_tier2->reconstructed_pictures_chroma_address[i]) ||
          !optional_address_ok(p.context_tier2->reconstructed_pictures_fcb_address[i]) ||
          !optional_address_ok(p.context_tier2->pre_encode_reconstructed_pictures_luma_address[i]) ||
          !optional_address_ok(p.context_tier2->pre_encode_reconstructed_pictures_chroma_address[i]) ||
          !optional_address_ok(p.context_tier2->pre_encode_reconstructed_pictures_fcb_address[i])) [[unlikely]] {
        return false;
      }
    }
    // The tier-2 form counts slots up to the last one in use (num_refs) and has no override.
    return p.context_override == nullptr && p.context_tier2->num_refs <= kRencodeMaxNumReconstructedPictures &&
           p.params.reconstructed_picture_index < kRencodeMaxNumReconstructedPictures;
  }
  const VcnEncCtx& c = *p.context;
  if (!address_ok(c.context_address) || c.num_reconstructed_pictures == 0 ||
      c.num_reconstructed_pictures > kRencodeMaxNumReconstructedPictures ||
      p.params.reconstructed_picture_index >= c.num_reconstructed_pictures) [[unlikely]] {
    return false;
  }
  if (five) {
    // The 5.0 legacy context names the metadata buffer per picture slot (frame context offsets inside it).
    if (p.context_override == nullptr || !address_ok(c.metadata_address)) [[unlikely]] return false;
    for (uint32_t i = 0; i < kRencodeMaxNumReconstructedPictures; ++i) {
      if (c.reconstructed_pictures_frame_context_buffer_offset[i] > (uint64_t{1} << 48) - 1 - c.metadata_address ||
          c.pre_encode_reconstructed_pictures_frame_context_buffer_offset[i] > (uint64_t{1} << 48) - 1 - c.metadata_address) [[unlikely]] {
        return false;
      }
    }
    return true;
  }
  return p.context_override == nullptr;
}

bool codec_ok(const VcnEncStream& s, const VcnEncPicture& p) {
  const uint32_t standard = s.context.standard;
  const bool h264 = p.h264 != nullptr, hevc = p.hevc != nullptr, av1 = p.av1 != nullptr;
  if (uint32_t(h264) + uint32_t(hevc) + uint32_t(av1) != 1) [[unlikely]] return false;
  const bool four = at_least(s, VcnEncodeGeneration::Vcn4);
  if (standard == kRencodeEncodeStandardH264) {
    if (!h264) [[unlikely]] return false;
    return p.h264->slice_control.slice_control_mode != kRencodeH264SliceControlModeVariableMbs || four;
  }
  if (standard == kRencodeEncodeStandardHevc) {
    if (!hevc) [[unlikely]] return false;
    return p.hevc->slice_control.slice_control_mode != kRencodeHevcSliceControlModeVariableCtbs || four;
  }
  if (!av1 || p.av1->instructions.instructions.empty() || !optional_address_ok(p.av1->cdf.cdf_address)) [[unlikely]] return false;
  return true;
}

bool slices(TaskWriter& t, const VcnEncPicture& p) {
  if (p.h264 != nullptr) {
    if (!t.put(p.h264->slice_control)) [[unlikely]] return false;
    if (p.h264->slice_control.slice_control_mode == kRencodeH264SliceControlModeVariableMbs) return t.put(p.h264->slice_info);
    return true;
  }
  if (p.hevc != nullptr) {
    if (!t.put(p.hevc->slice_control)) [[unlikely]] return false;
    if (p.hevc->slice_control.slice_control_mode == kRencodeHevcSliceControlModeVariableCtbs) return t.put(p.hevc->slice_info);
    return true;
  }
  return true;   // AV1: no slice control
}

bool spec_misc_and_deblocking(TaskWriter& t, const VcnEncPicture& p) {
  if (p.h264 != nullptr) return t.put(p.h264->spec_misc) && t.put(p.h264->deblocking);
  if (p.hevc != nullptr) return t.put(p.hevc->spec_misc) && t.put(p.hevc->deblocking);
  return t.put(p.av1->spec_misc);   // AV1: no deblocking packet
}

bool headers(TaskWriter& t, const VcnEncPicture& p) {
  const bool five = at_least(t.stream, VcnEncodeGeneration::Vcn5);
  if (p.av1 != nullptr) {
    if (five && !t.put(p.av1->tile_config)) [[unlikely]] return false;
    if (!t.put(p.av1->instructions) || !t.put(p.params)) [[unlikely]] return false;
    if (five && !t.put(p.av1->params)) [[unlikely]] return false;
    return t.put(p.av1->cdf);
  }
  if (!t.put(p.slice_header) || !t.put(p.params)) [[unlikely]] return false;
  if (p.h264 != nullptr) return t.put(p.h264->params);
  return five ? t.put(p.hevc->params) : true;
}

}  // namespace

EncodeStatus vcn_encode_picture_task(DwordWriter& w, const VcnEncStream& stream, const VcnEncPicture& p) {
  if (!stream_ok(stream) || !codec_ok(stream, p) || !context_ok(stream, p)) [[unlikely]] return EncodeStatus::BadValue;
  const bool five = at_least(stream, VcnEncodeGeneration::Vcn5);
  const bool rate_change = p.need_rate_control || p.need_rc_per_pic;
  if (!address_ok(p.header.session.session_address) || !address_ok(p.params.input_luma_address) ||
      !address_ok(p.params.input_chroma_address) || !address_ok(p.bitstream.bitstream_address) ||
      !address_ok(p.feedback.feedback_address) || !optional_address_ok(p.statistics.statistics_address) ||
      (five && !address_ok(p.metadata.metadata_address))) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (p.qp_map.qp_map_type != kRencodeQpMapTypeNone ? !address_ok(p.qp_map.qp_map_address) : !optional_address_ok(p.qp_map.qp_map_address))
      [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (p.num_temporal_layers == 0 || p.num_temporal_layers > kRencodeMaxNumTemporalLayers || p.temporal_layer_index >= p.num_temporal_layers ||
      (rate_change && p.layers.size() != p.num_temporal_layers)) [[unlikely]] {
    return EncodeStatus::BadValue;
  }
  if (p.preset.preset_mode < kRencodeIbOpSetSpeedEncodingMode || p.preset.preset_mode > kRencodeIbOpSetHighQualityEncodingMode ||
      p.bitstream.video_bitstream_buffer_size == 0 ||
      p.bitstream.video_bitstream_data_offset >= p.bitstream.video_bitstream_buffer_size) [[unlikely]] {
    return EncodeStatus::BadValue;
  }

  TaskWriter t{w, stream, {}, 0};
  bool ok = t.open(p.header) && slices(t, p);
  if (ok && rate_change) {
    ok = t.put(VcnEncLayerControl{p.num_temporal_layers, p.num_temporal_layers});
    for (uint32_t i = 0; ok && i < p.num_temporal_layers; ++i) {
      if (p.need_rate_control) ok = t.layer_select(i) && t.put(p.layers[i].rc_layer_init);
      if (ok && p.need_rc_per_pic) ok = t.layer_select(i) && t.rc_per_pic(p.layers[i]);
    }
  }
  ok = ok && t.layer_select(p.temporal_layer_index) && t.put(p.quality) && slices(t, p) && spec_misc_and_deblocking(t, p) && headers(t, p);
  if (ok) ok = p.context_tier2 != nullptr ? t.put(*p.context_tier2) : t.put(*p.context);
  if (ok && five && p.context_override != nullptr) ok = t.put(*p.context_override);
  ok = ok && t.put(p.bitstream) && t.put(p.feedback);
  if (ok && five) ok = t.put(p.metadata);
  if (ok && p.statistics.statistics_address != 0) ok = t.put(p.statistics);
  ok = ok && t.put(p.intra_refresh) && t.put(p.qp_map);
  if (ok && at_least(stream, VcnEncodeGeneration::Vcn2)) ok = t.put(p.input_format) && t.put(p.output_format);
  ok = ok && t.put(p.preset) && t.put(VcnEncOpEnc{});
  if (!ok) [[unlikely]] return EncodeStatus::NoSpace;
  return t.close();
}

EncodeStatus vcn_encode_destroy_task(DwordWriter& w, const VcnEncStream& stream, const VcnEncTaskHeader& header) {
  const uint8_t gen = static_cast<uint8_t>(stream.context.generation);
  if (gen < 1 || gen > 5 || !address_ok(header.session.session_address)) [[unlikely]] return EncodeStatus::BadValue;
  TaskWriter t{w, stream, {}, 0};
  if (!t.open(header) || !t.put(VcnEncOpClose{})) [[unlikely]] return EncodeStatus::NoSpace;
  return t.close();
}

FeedbackStatus read_vcn_encode_feedback(ConstByteView feedback, uint64_t bitstream_buffer_bytes, EncodeFeedback* out) {
  ByteReader r(feedback);
  uint32_t dw[kVcnEncodeFeedbackBytes / 4];
  for (uint32_t& d : dw) d = r.le32();
  if (!r.ok()) [[unlikely]] return FeedbackStatus::Truncated;
  if (dw[1] == 0) return FeedbackStatus::Pending;
  if (dw[8] > dw[6]) [[unlikely]] return FeedbackStatus::Malformed;
  const uint32_t bytes = dw[6] - dw[8];
  if (bitstream_buffer_bytes != 0 && bytes > bitstream_buffer_bytes) [[unlikely]] return FeedbackStatus::Malformed;
  EncodeFeedback f;
  f.bitstream_bytes = bytes;
  *out = f;
  return FeedbackStatus::Ready;
}

}  // namespace hardware::amd_video::encode
