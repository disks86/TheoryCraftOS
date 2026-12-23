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

// The buffer sizes the AMD video engines need per stream (docs/Hardware/AMD/VideoCodecs.md section 9.3): decode context buffers per codec
// and engine version, the DPB alignment, the encoder's session alignment, and the encoder's reconstructed-picture buffer (DPB) and metadata
// layout with the colocated, search-centre map, pre-encode and AV1 context parts. Pure arithmetic on stream parameters that come from a
// user (untrusted): every size is range-checked and every product is computed in 64 bits from bounded inputs, so nothing can wrap.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_video {

// Largest picture side any of these engines takes (the capability tables stop at 8192 for decode and 16384 for JPEG); larger input is
// refused before any arithmetic.
inline constexpr uint32_t kMaxPictureSide = 16384;
// The most references a decode context is sized for (H.264 and HEVC: 16 + the current picture).
inline constexpr uint32_t kMaxDecodeReferences = 17;
// RDECODE_SESSION_CONTEXT_SIZE: every session buffer adds this to the codec context.
inline constexpr uint64_t kDecodeSessionContextBytes = 128 * 1024;

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint64_t div_up(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }

// --- Decode contexts (9.3). `width`/`height` in pixels (1..kMaxPictureSide), `refs` 1..kMaxDecodeReferences.

// H.264: refs x align(wmb x hmb x 192, 256).
[[nodiscard]] bool avc_context_bytes(uint32_t width, uint32_t height, uint32_t refs, uint64_t* out);
// HEVC 8-bit: ((w + 255) / 16) x ((h + 255) / 16) x 16 x refs + 52 KiB; 10-bit: the 64x64-CTB formula of 9.3.
[[nodiscard]] bool hevc_context_bytes(uint32_t width, uint32_t height, uint32_t refs, bool ten_bit, uint64_t* out);
// VP9 (VCN only): probability contexts plus the collocated and left-tile buffers, larger from VCN 2.0 on, plus 8 x 2 x 4096 for 10-bit.
[[nodiscard]] bool vp9_context_bytes(VcnModel vcn, bool ten_bit, uint64_t* out);

// AV1 frame-context versions: 0 on VCN 3.x, 1 on VCN 4.0.x and 4.0.3, 2 on VCN 5.x. Empty on versions without AV1 decode (VCN 1, 2).
enum class Av1ContextVersion : uint8_t { V0, V1, V2 };
Optional<Av1ContextVersion> av1_context_version(VcnModel vcn);
// The AV1 context (independent of the stream): 36 416 512 / 36 389 888 / 36 688 896 bytes.
uint64_t av1_context_bytes(Av1ContextVersion version);

// DPB and context alignment in bytes. UVD before Vega 16, UVD 7 32. VCN: 64 on VCN 5; from VCN 2.0 on 64 for HEVC 10-bit, VP9 and AV1 when
// the width is above 32; 32 otherwise.
enum class DecodeCodec : uint8_t { Avc, Hevc, Hevc10, Vp9, Av1, Other };
uint32_t uvd_dpb_alignment(UvdModel uvd);
uint32_t vcn_dpb_alignment(VcnModel vcn, DecodeCodec codec, uint32_t width);

// --- Encoder session (9.3 table): the aligned picture size the session-init packet carries.

enum class EncodeEngine : uint8_t { Vce, UvdEnc, Vcn };
enum class EncodeCodec : uint8_t { H264, Hevc, Av1 };
struct EncodeAlignment {
  uint32_t width = 0, height = 0;
};
// Empty for a combination that has no encoder (VCE: H.264 only; UVD-ENC: HEVC only; AV1 encode from VCN 4 on). `vcn` is the VCN IP
// version (5.0.x and 5.3 differ for AV1); ignored for VCE and UVD-ENC.
Optional<EncodeAlignment> encode_alignment(EncodeEngine engine, EncodeCodec codec, IpVersion vcn);
struct EncodeSessionSize {
  uint32_t width = 0, height = 0;
};
// Aligns a picture to the session alignment. AV1 with a height alignment of 16: a height that is a multiple of 8 but not of 16 becomes
// height + 2 (the firmware's coded height; the document's wording "aligned to 16 after adding 2" describes the same value as Mesa writes).
[[nodiscard]] bool encode_session_size(EncodeEngine engine, EncodeCodec codec, IpVersion vcn, uint32_t width, uint32_t height,
                                       EncodeSessionSize* out);

// --- Encoder reconstructed pictures (9.3, Mesa radeon_vcn_enc.c as the document summarises it).

inline constexpr uint32_t kEncodeBufferAlignment = 256;
inline constexpr uint32_t kEncodeMaxReconstructed = 34;              // RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES
inline constexpr uint64_t kEncodeAv1SdbContextBytes = 947200;        // AV1 super-block intermediate context
inline constexpr uint64_t kEncodeAv1CdfBytes = 22528;                // per picture
inline constexpr uint64_t kEncodeAv1CdefBytes = 1536;                // per picture
inline constexpr uint64_t kEncodeMetadataPerPicture = 1024;          // VCN 5

struct EncodeDpbParams {
  IpVersion vcn;                           // the VCN IP version (VCN 1.0 on); 5.0.0 has no search-centre map, later 5.x has
  EncodeCodec codec = EncodeCodec::H264;
  uint32_t width = 0, height = 0;          // the stream's picture size (1..kMaxPictureSide)
  uint32_t pictures = 0;                   // reconstructed pictures, 1..kEncodeMaxReconstructed
  bool ten_bit = false;
  bool b_frames = false;                   // H.264 only: needs the colocated buffer, drops the search-centre map
  uint32_t pre_encode_scale = 0;           // 0 off, 1, 2 or 4 (RENCODE_PREENCODE_MODE_*)
  bool preenc_pitch_workaround = false;    // the firmware writes the pre-encode input with the full pitch
};
struct EncodePicture {
  uint64_t luma = 0, chroma = 0;           // offsets in the DPB
  uint64_t av1_cdf = 0, av1_cdef = 0;      // before VCN 5: in the DPB; VCN 5: in the picture's metadata block (relative to it)
  uint64_t metadata = 0;                   // VCN 5: the picture's block in the metadata buffer
  uint64_t colocated = 0;                  // VCN 5 H.264 with B frames: relative to the metadata block
};
struct EncodeDpbLayout {
  uint32_t aligned_width = 0, aligned_height = 0;   // aligned to the reconstruction unit (16 H.264, 64 HEVC/AV1)
  uint32_t pitch = 0;                                // luma pitch; chroma pitch = pitch (before VCN 5) or pitch / 2 (VCN 5)
  uint32_t chroma_pitch = 0;
  uint64_t luma_bytes = 0, chroma_bytes = 0;
  uint32_t pre_pitch = 0, pre_input_pitch = 0, pre_height = 0;
  uint64_t pre_luma_bytes = 0, pre_chroma_bytes = 0, pre_input_plane_bytes = 0;
  uint64_t colocated_bytes = 0;                      // H.264 with B frames
  uint64_t search_map_bytes = 0;                     // 0 when there is none
  bool has_colocated = false, has_search_map = false, has_sdb = false;
  uint64_t colocated = 0, search_map = 0, rgb[3] = {0, 0, 0}, sdb = 0;   // offsets (search map: in the metadata buffer on VCN 5)
  EncodePicture picture[kEncodeMaxReconstructed];
  EncodePicture pre_picture[kEncodeMaxReconstructed];
  uint64_t dpb_bytes = 0;
  uint64_t metadata_bytes = 0;                       // VCN 5 only
};
[[nodiscard]] bool encode_dpb_layout(const EncodeDpbParams& params, EncodeDpbLayout* out);

}  // namespace hardware::amd_video
