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

// The VCN encode tasks (docs/Hardware/AMD/VideoCodecs.md 10.6 and 10.7, VideoCodecs.EncodeCommands.md part 3 packet orders) built from the
// generated packets of AmdVideoVcnEncodePackets, and the reader of the feedback the VCN encoder writes (part 2).
//
//   begin:   session info, task info, OP_INITIALIZE, session init, layer control, RC session init, encode latency, then per temporal layer
//            {layer select, RC layer init, layer select, RC per picture}, OP_INIT_RC, OP_INIT_RC_VBV_BUFFER_LEVEL;
//   encode:  session info, task info, slice control, [layer control and per layer {layer select, RC layer init} and/or {layer select,
//            RC per picture} when the rate control changed], layer select (the picture's layer), quality params, slice control, spec misc,
//            deblocking filter, the headers (H.264/HEVC: slice header template, encode params, codec encode params; AV1: tile config,
//            bitstream instructions, encode params, codec encode params, CDF default table), context, context override, bitstream,
//            feedback, metadata, statistics, intra refresh, QP map, input format, output format, the preset operation, OP_ENCODE;
//   destroy: session info, task info, OP_CLOSE_SESSION.
// A packet a generation's emitter does not have is left out (radeonsi's "dummy" packets): slice control and deblocking for AV1, the
// codec encode params of HEVC before VCN 5 and of AV1 on VCN 4, the tile config before VCN 5, input/output format on VCN 1, metadata and
// the context override before VCN 5 (and the override with the tier-2 context), the statistics packet without a statistics buffer.
// The task size (task info dword 2) counts the task-info packet and every packet after it. From VCN 4 on the task is wrapped in an
// engine-info packet of type encode (10.7), with the signature packet when asked.
//
// Every builder checks its arguments before it writes anything; then the only failure left is a view too short for the task
// (EncodeStatus::NoSpace), after which the view's contents must not be submitted.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodeTasks.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnEncodePackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video::encode {

// The emitter generation of a VCN model; false for VcnModel::None.
[[nodiscard]] bool vcn_encode_generation(VcnModel model, VcnEncodeGeneration* out);
constexpr bool vcn_encode_unified(VcnEncodeGeneration generation) { return generation >= VcnEncodeGeneration::Vcn4; }

// Which rate-control-per-picture packet the stream uses on VCN 1 to 4 (radeonsi's use_rc_per_pic_ex); VCN 5 always sends the
// RATE_CONTROL_PER_PICTURE identifier with the 5.0 layout, which is the extended one.
enum class VcnRcPerPicForm : uint8_t { Legacy, Extended };

struct VcnEncStream {
  VcnEncodeContext context;           // generation and RENCODE_ENCODE_STANDARD_*
  VcnRcPerPicForm rc_form = VcnRcPerPicForm::Legacy;
  bool signature = false;             // VCN 4+: put the signature packet before the engine-info packet
};

struct VcnEncTaskHeader {
  VcnEncSessionInfo session;          // interface_version from encoder_interface_version(), session_address the session buffer
  VcnEncTaskInfo task;
};

// One temporal layer's rate control: the layer-init packet and the per-picture packet in the stream's form.
struct VcnEncLayer {
  VcnEncRcLayerInit rc_layer_init;
  VcnEncRcPerPic rc_per_pic;          // VcnRcPerPicForm::Legacy on VCN 1-4, and always on VCN 5 (its 5.0 fields)
  VcnEncRcPerPicEx rc_per_pic_ex;     // VcnRcPerPicForm::Extended on VCN 1-4
};

struct VcnEncBegin {
  VcnEncTaskHeader header;
  VcnEncSessionInit session_init;     // encode_standard must equal the stream's
  VcnEncLayerControl layer_control;
  VcnEncRcSessionInit rc_session_init;
  VcnEncEncodeLatency latency;
  ArrayView<const VcnEncLayer> layers;   // layer_control.num_temporal_layers entries
};
// BadValue: an unknown generation or standard, AV1 before VCN 4, a session buffer of 0 or past 48 bits, a session-init standard that
// differs from the stream's, no temporal layer or more than RENCODE_MAX_NUM_TEMPORAL_LAYERS, more layers than max_num_temporal_layers,
// or `layers` not holding exactly num_temporal_layers entries.
[[nodiscard]] EncodeStatus vcn_encode_begin_task(DwordWriter& w, const VcnEncStream& stream, const VcnEncBegin& begin);

struct VcnEncH264 {
  VcnEncSliceControlH264 slice_control;
  VcnEncSliceInfoH264 slice_info;     // sent when slice_control_mode is VARIABLE_MBS (VCN 4+)
  VcnEncSpecMisc spec_misc;
  VcnEncDeblockingFilterH264 deblocking;
  VcnEncEncodeParamsH264 params;
};
struct VcnEncHevc {
  VcnEncSliceControlHevc slice_control;
  VcnEncSliceInfoHevc slice_info;     // sent when slice_control_mode is VARIABLE_CTBS (VCN 4+)
  VcnEncSpecMiscHevc spec_misc;
  VcnEncDeblockingFilterHevc deblocking;
  VcnEncEncodeParamsHevc params;      // VCN 5
};
struct VcnEncAv1 {
  VcnEncSpecMiscAv1 spec_misc;
  VcnEncTileConfigAv1 tile_config;    // VCN 5
  VcnEncObuInstruction instructions;  // the bitstream instruction stream (not empty)
  VcnEncEncodeParamsAv1 params;       // VCN 5
  VcnEncCdfDefaultTable cdf;
};

// The packets of one picture. The codec part matching the stream's standard and one context form must be given (non-owning; they must
// outlive the call).
struct VcnEncPicture {
  VcnEncTaskHeader header;
  bool need_rate_control = false;     // a layer's rate control changed: send its RC layer init again
  bool need_rc_per_pic = false;       // a layer's per-picture rate control changed
  ArrayView<const VcnEncLayer> layers;   // the stream's temporal layers (read only when either flag is set)
  uint32_t num_temporal_layers = 1;
  uint32_t temporal_layer_index = 0;     // the picture's layer
  VcnEncQualityParams quality;
  const VcnEncH264* h264 = nullptr;
  const VcnEncHevc* hevc = nullptr;
  const VcnEncAv1* av1 = nullptr;
  VcnEncSliceHeader slice_header;     // H.264 / HEVC: the template and its instruction pairs
  VcnEncEncodeParams params;
  const VcnEncCtx* context = nullptr;            // the context buffer with offsets (every generation; DPB_LEGACY on VCN 5)
  const VcnEncCtxTier2* context_tier2 = nullptr; // VCN 5 DPB_TIER_2: one surface per reference slot
  const VcnEncCtxOverride* context_override = nullptr;   // VCN 5 with `context`: required
  VcnEncBitstream bitstream;
  VcnEncFeedback feedback;
  VcnEncMetadata metadata;            // VCN 5
  VcnEncEncodeStatistics statistics;  // sent when statistics_address is not 0
  VcnEncIntraRefresh intra_refresh;
  VcnEncQpMap qp_map;
  VcnEncInputFormat input_format;     // VCN 2+
  VcnEncOutputFormat output_format;   // VCN 2+
  VcnEncOpPreset preset;
};
// BadValue: an unknown generation or standard; a missing or extra codec part; neither or both context forms, the tier-2 form before
// VCN 5, a missing override on VCN 5 with the legacy form; a session, input, context, bitstream, feedback, metadata (VCN 5) or QP map
// (type not NONE) address of 0, or any address past 48 bits; a temporal layer index at or past the layer count; `layers` not holding
// num_temporal_layers entries when a rate-control flag is set; more than RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES reconstructed pictures
// or a reconstructed index outside them; a variable slice mode before VCN 4 (no identifier); an empty AV1 instruction stream; a preset
// that is not one of the RENCODE_IB_OP_SET_*_ENCODING_MODE operations; a bitstream data offset at or past the bitstream buffer size.
[[nodiscard]] EncodeStatus vcn_encode_picture_task(DwordWriter& w, const VcnEncStream& stream, const VcnEncPicture& picture);
// BadValue: an unknown generation, a session buffer of 0 or past 48 bits.
[[nodiscard]] EncodeStatus vcn_encode_destroy_task(DwordWriter& w, const VcnEncStream& stream, const VcnEncTaskHeader& header);

// --- Feedback (part 2): dword 1 non-zero once the task finished with data; the bitstream size is dword 6 - dword 8.
inline constexpr uint32_t kVcnEncodeFeedbackBytes = 36;   // dwords 0 to 8
// Pending while dword 1 is 0; Malformed when dword 8 is larger than dword 6 or the size passes `bitstream_buffer_bytes` (0 = unchecked).
[[nodiscard]] FeedbackStatus read_vcn_encode_feedback(ConstByteView feedback, uint64_t bitstream_buffer_bytes, EncodeFeedback* out);

}  // namespace hardware::amd_video::encode
