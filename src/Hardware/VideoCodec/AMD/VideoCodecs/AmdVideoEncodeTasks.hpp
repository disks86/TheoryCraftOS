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

// The VCE and UVD-ENC encode tasks (docs/Hardware/AMD/VideoCodecs.md 10.5 and 10.6, VideoCodecs.EncodeCommands.md part 3 packet orders)
// built from the generated packets of AmdVideoEncodePackets, and the readers of the feedback the two encoders write (part 2).
//
// VCE (H.264, VCE 1.0 to 4.x, firmware 40 and later):
//   create:  session, task info (create), create, the configuration (rate control, config extension, motion estimation, RDO,
//            picture control), feedback buffer;
//   config:  session, task info (config, feedback index 0xffffffff), the configuration (a rate-control change between frames);
//   encode:  session, task info (encode), context buffer, bitstream buffer, auxiliary buffer (dual-pipe parts only), encode, feedback;
//   destroy: session, task info (destroy), feedback buffer, destroy.
// UVD-ENC (HEVC, UVD 6 and 7 encode rings):
//   begin:   session info, task info, OP_INITIALIZE, session init, slice control, spec misc, deblocking, layer control, RC session init,
//            quality, then per temporal layer {layer select, RC layer init, layer select, RC per picture}, OP_INIT_RC, OP_INIT_RC_VBV;
//   encode:  session info, task info, [per temporal layer {layer select, [RC layer init], [RC per picture]} when either changed],
//            layer select (the picture's layer), slice header, encode params, context, bitstream, feedback, intra refresh, the preset
//            operation, OP_ENCODE;
//   destroy: session info, task info, OP_CLOSE_SESSION.
// The UVD-ENC task size (task info dword 2) counts the task-info packet and every packet after it, and is patched when the task is
// complete.
//
// Every builder checks its arguments before it writes anything; then the only failure left is a view too short for the task
// (EncodeStatus::NoSpace), after which the view's contents must not be submitted.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEncodePackets.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_video::encode {

enum class EncodeStatus : uint8_t {
  Ok,
  NoSpace,        // the view is too short for the task
  BadHandle,      // VCE stream handle 0 (the kernel's checker rejects it: no session)
  BadFirmware,    // VCE firmware older than 40, which radeonsi does not drive
  BadValue,       // an argument the packets cannot carry or that contradicts another (see each builder)
};
const char* encode_status_name(EncodeStatus status);

// --- VCE

// The task operations radeonsi puts in VCE task info (the document lists the packet but not the values: status file, open gaps).
enum class VceTaskOperation : uint32_t { Create = 0, Destroy = 1, Config = 2, Encode = 3 };
inline constexpr uint32_t kVceConfigFeedbackIndex = 0xFFFFFFFFu;
inline constexpr uint32_t kVceMinimumFirmwareMajor = 40;
// The create packet's address-mode word radeonsi sends from firmware 52 on (0 before); resolved from the reference driver (open gaps).
inline constexpr uint32_t kVceAddrModeFirmware52 = 0x01000201u;
constexpr uint32_t vce_create_addr_mode(uint32_t firmware_major) { return firmware_major >= 52 ? kVceAddrModeFirmware52 : 0u; }
// The CPB reserve of a dual-pipe encoder at the start of the context buffer: RVCE_MAX_AUX_BUFFER_NUM x row size x 2 = 1310720 bytes.
inline constexpr uint64_t kVceDualPipeReserveBytes = uint64_t(kRvceMaxAuxBufferNum) * kRvceMaxBitstreamOutputRowSize * 2u;
// radeonsi's dual-pipe parts: Tonga and every later chip with a VCE except Stoney, Polaris 11, Polaris 12 and VegaM (Fiji, Carrizo,
// Polaris 10 and the VCE 4 Vegas included). False for chips without VCE.
bool vce_dual_pipe(Chip chip);

struct VceConfig {
  VceRateControl rate_control;
  VceConfigExtension extension;
  VceMotionEstimation motion_estimation;
  VceRdo rdo;
  VcePicControl pic_control;
};

// BadValue: a create width or height of 0 or one that does not align to 16 within 32 bits.
[[nodiscard]] EncodeStatus vce_create_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceCreate& create,
                                           const VceConfig& config, const VceFeedbackBuffer& feedback);
[[nodiscard]] EncodeStatus vce_config_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceConfig& config);

struct VceEncodeTask {
  VceContextBuffer context;
  VceBitstreamBuffer bitstream;
  VceEncode encode;
  VceFeedbackBuffer feedback;
  bool dual_pipe = false;            // vce_dual_pipe() of the chip: adds the auxiliary-buffer packet
  uint32_t feedback_index = 0;
};
// BadValue: the bitstream size differs between the bitstream-buffer and encode packets (both are bs_size - bs_offset), the bitstream
// size or a buffer address is 0, or the picture rows do not align to 16 within 32 bits.
[[nodiscard]] EncodeStatus vce_encode_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceEncodeTask& task);
[[nodiscard]] EncodeStatus vce_destroy_task(DwordWriter& w, const VcePacketContext& ctx, uint32_t handle, const VceFeedbackBuffer& feedback);

// --- UVD-ENC

// One temporal layer's rate control: the layer-init packet (stream parameters) and the per-picture packet.
struct UvdEncLayer {
  UvdEncRcLayerInit rc_layer_init;
  UvdEncRcPerPic rc_per_pic;
};

struct UvdEncTaskHeader {
  UvdEncSessionInfo session;
  UvdEncTaskInfo task;
};

struct UvdEncBegin {
  UvdEncTaskHeader header;
  UvdEncSessionInit session_init;
  UvdEncSliceControl slice_control;
  UvdEncSpecMisc spec_misc;
  UvdEncDeblockingFilter deblocking;
  UvdEncLayerControl layer_control;
  UvdEncRcSessionInit rc_session_init;
  UvdEncQualityParams quality;
  ArrayView<const UvdEncLayer> layers;   // layer_control.num_temporal_layers entries
};
// BadValue: a session buffer of 0, no temporal layer, more layers than max_num_temporal_layers, or `layers` not holding exactly
// num_temporal_layers entries.
[[nodiscard]] EncodeStatus uvd_enc_begin_task(DwordWriter& w, const UvdEncBegin& begin);

struct UvdEncPicture {
  UvdEncTaskHeader header;
  bool need_rate_control = false;        // a layer's rate control changed: send its RC layer init again
  bool need_rc_per_pic = false;          // a layer's per-picture rate control changed
  ArrayView<const UvdEncLayer> layers;   // the stream's temporal layers (read only when either flag is set)
  uint32_t num_temporal_layers = 1;      // the stream's layer count (layer_control.num_temporal_layers)
  uint32_t temporal_layer_index = 0;     // the picture's layer
  UvdEncSliceHeader slice_header;
  UvdEncEncodeParams params;
  UvdEncCtx context;
  UvdEncBitstream bitstream;
  UvdEncFeedback feedback;
  UvdEncIntraRefresh intra_refresh;
  uint32_t preset = kRencUvdIbOpSetBalanceEncodingMode;   // RENC_UVD_IB_OP_SET_SPEED/BALANCE/QUALITY_ENCODING_MODE
};
// BadValue: a session, input, context, bitstream or feedback address of 0; a temporal layer index at or past the layer count; `layers`
// not holding num_temporal_layers entries when a rate-control flag is set; more than RENC_UVD_MAX_NUM_RECONSTRUCTED_PICTURES
// reconstructed pictures, or a reconstructed or reference index outside them (the reference index may be 0xffffffff: no reference);
// a preset that is not one of the three encoding-mode operations; a bitstream data offset at or past the bitstream buffer size.
[[nodiscard]] EncodeStatus uvd_enc_encode_task(DwordWriter& w, const UvdEncPicture& picture);
[[nodiscard]] EncodeStatus uvd_enc_destroy_task(DwordWriter& w, const UvdEncTaskHeader& header);

// --- Feedback (part 2)

enum class FeedbackStatus : uint8_t {
  Ready,        // the task finished: the size (and offset) are valid
  Pending,      // VCE: dword 1 still 0
  NotEncoded,   // UVD-ENC: RENC_UVD_FEEDBACK_STATUS_NOT_ENCODED
  Failed,       // UVD-ENC: another non-zero status
  Truncated,    // the view is shorter than the feedback structure
  Malformed,    // the sizes contradict each other or the bitstream buffer
};
inline constexpr uint32_t kVceFeedbackBytes = 40;            // dwords 0 to 9
inline constexpr uint32_t kUvdEncFeedbackBytes = 40;         // radeon_uvd_enc_feedback_t

struct EncodeFeedback {
  uint32_t bitstream_offset = 0;   // UVD-ENC: bitstream_offset; VCE: 0
  uint32_t bitstream_bytes = 0;
  uint32_t status = 0;             // UVD-ENC: the raw status
  uint32_t filler_bytes = 0;       // UVD-ENC: filler_data_size when enabled_filler_data
};
// VCE: Pending while dword 1 is 0; else the size is dword 4 - dword 9 (Malformed when dword 9 is larger, or when the size passes
// `bitstream_buffer_bytes`, 0 = unchecked).
[[nodiscard]] FeedbackStatus read_vce_feedback(ConstByteView feedback, uint64_t bitstream_buffer_bytes, EncodeFeedback* out);
// UVD-ENC: Ready when status is 0, with size = bitstream_size - extra_bytes at bitstream_offset (0 bytes when has_bitstream is 0);
// Malformed when extra_bytes is larger than bitstream_size or the data passes the end of the bitstream buffer.
[[nodiscard]] FeedbackStatus read_uvd_enc_feedback(ConstByteView feedback, uint64_t bitstream_buffer_bytes, EncodeFeedback* out);

}  // namespace hardware::amd_video::encode
