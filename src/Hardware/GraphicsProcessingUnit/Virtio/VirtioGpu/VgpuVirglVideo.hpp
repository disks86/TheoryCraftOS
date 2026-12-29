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

// virgl video (docs/Hardware/Virtual/VirtioGpu.md section 13, the VirglVideo companion, the section 16 row "Video profile and chroma
// numbering differ between Mesa and virglrenderer").
//
// Numbering: the profile, entrypoint and chroma-format values of CREATE_VIDEO_CODEC, of the picture descriptor's base.profile and of the
// caps' video_caps[] are interpreted by the host with its own copy of the Gallium enumerations, which numbers them differently from Mesa's
// from VC1 on. The unit always sends and reads the host's numbers; vgpu_video_*_to_host / _to_mesa translate a Mesa (Gallium) number for
// callers that think in Mesa's, and a value that only one side has (HEVC_MAIN10_444 and friends, AV1_PROFILE2, PROCESSING on the guest,
// MPEG4_SIMPLE / ADVANCED_SIMPLE on the host) has no translation.
//
// Host checks (vrend_video.c, as the companion gives them): CREATE_VIDEO_CODEC is refused for profile UNKNOWN or at least the host's MAX
// (26), entrypoint UNKNOWN or above ENCODE, chroma format at least the host's NONE (5). The unit refuses those before they are encoded, and
// also a codec the host's caps do not list (no video_caps entry of that profile and entrypoint) or larger than the entry's max_width /
// max_height (the host would fail to create it later, losing the frame and not the context, but nothing can come of it).
//
// VgpuVirglVideo keeps the order of section 13 for the codecs and buffers it created: a codec, buffers, then per frame BEGIN_FRAME,
// DECODE_BITSTREAM (bitstream entrypoint) or ENCODE_BITSTREAM (encode entrypoint), END_FRAME on the same codec and buffer. The commands
// themselves are the stream's typed encoders (VgpuVirglStream::create_video_codec ...), which any caller can also use directly.
//
// VgpuVideoDescriptor builds one picture descriptor (the union virgl_picture_desc member of a codec) in native byte order: its base (the
// host's profile number, entrypoint, protected playback and decryption key), then any member by its generated companion offset, each write
// bounds-checked against the member structure's size.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsetLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglVideoTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::virtio_gpu {

// --- numbering (VirglVideo companion, "Codec enumerations")
[[nodiscard]] Optional<uint32_t> vgpu_video_profile_to_host(uint32_t mesa);
[[nodiscard]] Optional<uint32_t> vgpu_video_profile_to_mesa(uint32_t host);
[[nodiscard]] Optional<uint32_t> vgpu_video_entrypoint_to_host(uint32_t mesa);
[[nodiscard]] Optional<uint32_t> vgpu_video_entrypoint_to_mesa(uint32_t host);
[[nodiscard]] Optional<uint32_t> vgpu_video_chroma_to_host(uint32_t mesa);
[[nodiscard]] Optional<uint32_t> vgpu_video_chroma_to_mesa(uint32_t host);
// The enumeration name of a host profile number ("MPEG4_AVC_HIGH"), nullptr when the host has none.
const char* vgpu_video_host_profile_name(uint32_t host);
// The host's own CREATE_VIDEO_CODEC checks (host numbers).
bool vgpu_video_codec_accepted(uint32_t profile, uint32_t entrypoint, uint32_t chroma_format);

// Which picture-descriptor structure a codec uses.
enum class VgpuVideoCodecKind : uint8_t { None, Mpeg12, Mpeg4, Vc1, H264, H265, Mjpeg, Vp9, Av1 };
// The family of a host profile number (None for UNKNOWN, MAX and anything above).
VgpuVideoCodecKind vgpu_video_codec_kind(uint32_t host_profile);

// The video_caps entry for (host profile, host entrypoint), if the host reported one.
Optional<VgpuVirglVideoCaps> vgpu_video_find_caps(const VgpuVirglCaps& caps, uint32_t profile, uint32_t entrypoint);

// One union virgl_picture_desc member.
enum class VgpuVideoDescriptorKind : uint8_t { Mpeg12, Mpeg4, Vc1, H264, H265, Mjpeg, Vp9, Av1, H264Encode, H265Encode };
// The bytes of a descriptor kind's structure.
uint32_t vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind kind);

class VgpuVideoDescriptor {
 public:
  static constexpr uint32_t kMaxBytes = wire::virgl_video::PictureDesc::kBytes;
  static constexpr uint32_t kMaxKeyBytes = wire::virgl_video::BasePictureDesc::kDecryptKeyBytes;

  // Starts a descriptor of `kind` (all bytes 0) with its base: the host profile (must belong to the kind's codec family), the host
  // entrypoint (ENCODE for the two encode kinds, BITSTREAM for the others), protected playback and a decryption key of at most 256 bytes
  // (key_size = its length). False leaves the descriptor empty.
  [[nodiscard]] bool begin(VgpuVideoDescriptorKind kind, uint32_t host_profile, uint32_t host_entrypoint, bool protected_playback = false,
                           ConstByteView key = {});
  bool started() const { return bytes_ != 0; }
  VgpuVideoDescriptorKind kind() const { return kind_; }
  uint32_t bytes() const { return bytes_; }
  // Members by their companion offset (wire::virgl_video::<Structure>::k<Member>): false when the member would not lie inside the
  // structure, is not naturally aligned, or (put_field) the value does not fit the bitfield.
  [[nodiscard]] bool put8(uint32_t offset, uint8_t value);
  [[nodiscard]] bool put16(uint32_t offset, uint16_t value);
  [[nodiscard]] bool put32(uint32_t offset, uint32_t value);
  [[nodiscard]] bool put_bytes(uint32_t offset, ConstByteView value);
  // A bitfield in the 32-bit word at `word_offset` (the companion's word offset of the field), other bits kept.
  [[nodiscard]] bool put_field(uint32_t word_offset, wire::virgl_video::Field field, uint32_t value);
  // Element `index` of an array member that starts at `offset` with elements `stride` bytes apart and `count` long.
  [[nodiscard]] bool put32_at(uint32_t offset, uint32_t stride, uint32_t count, uint32_t index, uint32_t value);
  uint32_t get32(uint32_t offset) const;
  uint8_t get8(uint32_t offset) const;
  // The finished descriptor, to be written into the descriptor resource.
  ConstByteView view() const { return ConstByteView(raw_).first(bytes_); }

 private:
  bool room(uint32_t offset, uint32_t size) const { return offset <= bytes_ && bytes_ - offset >= size && (offset & (size - 1)) == 0; }
  uint8_t raw_[kMaxBytes] = {};
  uint32_t bytes_ = 0;
  VgpuVideoDescriptorKind kind_ = VgpuVideoDescriptorKind::Mpeg12;
};

// virgl_video_encode_feedback as the host wrote it (stat NOT_STARTED, IN_PROGRESS, SUCCESS or FAILURE; coded_size the bytes written).
struct VgpuVideoFeedback {
  uint32_t stat = 0;
  uint32_t coded_size = 0;
};
// Empty when fewer than 8 bytes were read back or the status is not one of the four.
[[nodiscard]] Optional<VgpuVideoFeedback> vgpu_video_encode_feedback(ConstByteView bytes);

// The section 13 sequence over one stream.
class VgpuVirglVideo {
 public:
  static constexpr uint32_t kMaxCodecs = 32;
  static constexpr uint32_t kMaxBuffers = 128;
  static constexpr uint32_t kMaxPlanes = 3;   // the planes of a video buffer the unit sends (Y, U/UV, V)

  // The stream's caps decide what may be created (VgpuVirglStream::create_video_codec).
  explicit VgpuVirglVideo(VgpuVirglStream& stream) : stream_(stream) {}

  // CREATE_VIDEO_CODEC (checks above); the handle must not be one of this object's codecs.
  [[nodiscard]] VgpuVirglStatus create_codec(const VgpuVirglVideoCodec& codec);
  // DESTROY_VIDEO_CODEC; refused while a frame is open on it.
  [[nodiscard]] VgpuVirglStatus destroy_codec(uint32_t handle);
  // CREATE_VIDEO_BUFFER from 1..3 plane resources (virgl format of the buffer, its size).
  [[nodiscard]] VgpuVirglStatus create_buffer(uint32_t handle, uint32_t format, uint32_t width, uint32_t height,
                                              ArrayView<const uint32_t> planes);
  // DESTROY_VIDEO_BUFFER; refused while it is the target of an open frame.
  [[nodiscard]] VgpuVirglStatus destroy_buffer(uint32_t handle);
  // BEGIN_FRAME: the codec has no open frame.
  [[nodiscard]] VgpuVirglStatus begin_frame(uint32_t codec, uint32_t buffer);
  // DECODE_BITSTREAM in the open frame of a BITSTREAM codec, on that frame's buffer. `bitstream_bytes` must be non-zero.
  [[nodiscard]] VgpuVirglStatus decode(uint32_t codec, uint32_t buffer, uint32_t descriptor_resource, uint32_t bitstream_resource,
                                       uint32_t bitstream_bytes);
  // ENCODE_BITSTREAM in the open frame of an ENCODE codec whose frame buffer is `source`.
  [[nodiscard]] VgpuVirglStatus encode(uint32_t codec, uint32_t source, uint32_t destination_resource, uint32_t descriptor_resource,
                                       uint32_t feedback_resource);
  // END_FRAME of the open frame.
  [[nodiscard]] VgpuVirglStatus end_frame(uint32_t codec, uint32_t buffer);

  bool frame_open(uint32_t codec) const;
  uint32_t codecs() const;
  uint32_t buffers() const;

 private:
  struct Codec {
    uint32_t handle = 0;   // 0: free slot
    uint32_t profile = 0, entrypoint = 0;
    uint32_t frame_buffer = 0;   // the buffer of the open frame, 0 when none
    bool worked = false;         // a decode or encode was sent in the open frame
  };
  Codec* find_codec(uint32_t handle);
  const Codec* find_codec(uint32_t handle) const;
  int32_t find_buffer(uint32_t handle) const;
  Codec* find_codec_slot();
  int32_t find_buffer_slot() const;

  VgpuVirglStream& stream_;
  Codec codecs_[kMaxCodecs];
  uint32_t buffers_[kMaxBuffers] = {};
};

}  // namespace hardware::virtio_gpu
