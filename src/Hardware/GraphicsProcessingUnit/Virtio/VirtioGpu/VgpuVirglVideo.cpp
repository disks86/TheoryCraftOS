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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglVideo.hpp"

namespace hardware::virtio_gpu {

using namespace wire::virgl;
namespace video = wire::virgl_video;

namespace {

// Looks a value up on one side of a generated numbering table and answers the other side's (-1 entries never match: values are unsigned).
template <class Entry, uint64_t N>
Optional<uint32_t> translate(const Entry (&entries)[N], uint32_t value, bool from_mesa) {
  for (const Entry& e : entries) {
    const int32_t from = from_mesa ? e.mesa : e.host;
    const int32_t to = from_mesa ? e.host : e.mesa;
    if (from >= 0 && static_cast<uint32_t>(from) == value && to >= 0) return Optional<uint32_t>(static_cast<uint32_t>(to));
  }
  return {};
}

bool is_unknown_or_max(uint32_t host_profile) {
  return host_profile == static_cast<uint32_t>(video::Profile::kHostUnknown) ||
         host_profile >= static_cast<uint32_t>(video::Profile::kHostMax);
}

}  // namespace

// ---------------------------------------------------------------- numbering

Optional<uint32_t> vgpu_video_profile_to_host(uint32_t mesa) {
  // UNKNOWN and MAX are not profiles a codec can have.
  if (mesa == static_cast<uint32_t>(video::Profile::kMesaUnknown) || mesa >= static_cast<uint32_t>(video::Profile::kMesaMax)) [[unlikely]]
    return {};
  return translate(video::Profile::kEntries, mesa, true);
}

Optional<uint32_t> vgpu_video_profile_to_mesa(uint32_t host) {
  if (is_unknown_or_max(host)) [[unlikely]] return {};
  return translate(video::Profile::kEntries, host, false);
}

Optional<uint32_t> vgpu_video_entrypoint_to_host(uint32_t mesa) { return translate(video::Entrypoint::kEntries, mesa, true); }
Optional<uint32_t> vgpu_video_entrypoint_to_mesa(uint32_t host) { return translate(video::Entrypoint::kEntries, host, false); }
Optional<uint32_t> vgpu_video_chroma_to_host(uint32_t mesa) { return translate(video::ChromaFormat::kEntries, mesa, true); }
Optional<uint32_t> vgpu_video_chroma_to_mesa(uint32_t host) { return translate(video::ChromaFormat::kEntries, host, false); }

const char* vgpu_video_host_profile_name(uint32_t host) {
  for (const video::Profile::Entry& e : video::Profile::kEntries)
    if (e.host >= 0 && static_cast<uint32_t>(e.host) == host) return e.name;
  return nullptr;
}

bool vgpu_video_codec_accepted(uint32_t profile, uint32_t entrypoint, uint32_t chroma_format) {
  const bool profile_ok = !is_unknown_or_max(profile);
  const bool entry_ok = entrypoint != static_cast<uint32_t>(video::Entrypoint::kHostUnknown) &&
                        entrypoint <= static_cast<uint32_t>(video::Entrypoint::kHostEncode);
  const bool chroma_ok = chroma_format < static_cast<uint32_t>(video::ChromaFormat::kHostNone);
  return profile_ok & entry_ok & chroma_ok;
}

VgpuVideoCodecKind vgpu_video_codec_kind(uint32_t p) {
  using namespace video::Profile;
  const auto in = [p](int32_t first, int32_t last) { return p >= static_cast<uint32_t>(first) && p <= static_cast<uint32_t>(last); };
  if (in(kHostMpeg1, kHostMpeg2Main)) return VgpuVideoCodecKind::Mpeg12;
  if (in(kHostMpeg4Simple, kHostMpeg4AdvancedSimple)) return VgpuVideoCodecKind::Mpeg4;
  if (in(kHostVc1Simple, kHostVc1Advanced)) return VgpuVideoCodecKind::Vc1;
  if (in(kHostMpeg4AvcBaseline, kHostMpeg4AvcHigh444)) return VgpuVideoCodecKind::H264;
  if (in(kHostHevcMain, kHostHevcMain444)) return VgpuVideoCodecKind::H265;
  if (in(kHostJpegBaseline, kHostJpegBaseline)) return VgpuVideoCodecKind::Mjpeg;
  if (in(kHostVp9Profile0, kHostVp9Profile2)) return VgpuVideoCodecKind::Vp9;
  if (in(kHostAv1Main, kHostAv1Main)) return VgpuVideoCodecKind::Av1;
  return VgpuVideoCodecKind::None;
}

Optional<VgpuVirglVideoCaps> vgpu_video_find_caps(const VgpuVirglCaps& caps, uint32_t profile, uint32_t entrypoint) {
  const uint32_t count = caps.video_caps_count();
  for (uint32_t i = 0; i < count; ++i) {
    const Optional<VgpuVirglVideoCaps> c = caps.video_caps(i);
    if (c.has_value() && c.value().profile == profile && c.value().entrypoint == entrypoint) return c;
  }
  return {};
}

// ---------------------------------------------------------------- descriptors

uint32_t vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind kind) {
  switch (kind) {
    case VgpuVideoDescriptorKind::Mpeg12: return video::Mpeg12PictureDesc::kBytes;
    case VgpuVideoDescriptorKind::Mpeg4: return video::Mpeg4PictureDesc::kBytes;
    case VgpuVideoDescriptorKind::Vc1: return video::Vc1PictureDesc::kBytes;
    case VgpuVideoDescriptorKind::H264: return video::H264PictureDesc::kBytes;
    case VgpuVideoDescriptorKind::H265: return video::H265PictureDesc::kBytes;
    case VgpuVideoDescriptorKind::Mjpeg: return video::MjpegPictureDesc::kBytes;
    case VgpuVideoDescriptorKind::Vp9: return video::Vp9PictureDesc::kBytes;
    case VgpuVideoDescriptorKind::Av1: return video::Av1PictureDesc::kBytes;
    case VgpuVideoDescriptorKind::H264Encode: return video::H264EncPictureDesc::kBytes;
    case VgpuVideoDescriptorKind::H265Encode: return video::H265EncPictureDesc::kBytes;
  }
  return 0;
}

namespace {

VgpuVideoCodecKind family_of(VgpuVideoDescriptorKind kind) {
  switch (kind) {
    case VgpuVideoDescriptorKind::Mpeg12: return VgpuVideoCodecKind::Mpeg12;
    case VgpuVideoDescriptorKind::Mpeg4: return VgpuVideoCodecKind::Mpeg4;
    case VgpuVideoDescriptorKind::Vc1: return VgpuVideoCodecKind::Vc1;
    case VgpuVideoDescriptorKind::H264:
    case VgpuVideoDescriptorKind::H264Encode: return VgpuVideoCodecKind::H264;
    case VgpuVideoDescriptorKind::H265:
    case VgpuVideoDescriptorKind::H265Encode: return VgpuVideoCodecKind::H265;
    case VgpuVideoDescriptorKind::Mjpeg: return VgpuVideoCodecKind::Mjpeg;
    case VgpuVideoDescriptorKind::Vp9: return VgpuVideoCodecKind::Vp9;
    case VgpuVideoDescriptorKind::Av1: return VgpuVideoCodecKind::Av1;
  }
  return VgpuVideoCodecKind::None;
}

bool is_encode(VgpuVideoDescriptorKind kind) {
  return kind == VgpuVideoDescriptorKind::H264Encode || kind == VgpuVideoDescriptorKind::H265Encode;
}

}  // namespace

bool VgpuVideoDescriptor::begin(VgpuVideoDescriptorKind kind, uint32_t host_profile, uint32_t host_entrypoint, bool protected_playback,
                                ConstByteView key) {
  bytes_ = 0;
  ByteView(raw_).fill(0);
  const uint32_t wanted_entry = static_cast<uint32_t>(is_encode(kind) ? video::Entrypoint::kHostEncode : video::Entrypoint::kHostBitstream);
  if (vgpu_video_codec_kind(host_profile) != family_of(kind) || host_entrypoint != wanted_entry || key.size() > kMaxKeyBytes) [[unlikely]]
    return false;
  kind_ = kind;
  bytes_ = vgpu_video_descriptor_bytes(kind);
  // The base: profile (16 bits) and entry_point (8 bits) in the host's numbers, protected_playback, the key and its size.
  if (!put16(video::BasePictureDesc::kProfile, static_cast<uint16_t>(host_profile)) ||
      !put8(video::BasePictureDesc::kEntryPoint, static_cast<uint8_t>(host_entrypoint)) ||
      !put8(video::BasePictureDesc::kProtectedPlayback, protected_playback ? 1 : 0) ||
      !put_bytes(video::BasePictureDesc::kDecryptKey, key) ||
      !put32(video::BasePictureDesc::kKeySize, static_cast<uint32_t>(key.size()))) [[unlikely]] {
    bytes_ = 0;
    return false;
  }
  return true;
}

// Native byte order: every target the OS builds for is little-endian (VgpuShared.hpp), so the bytes are written low first.
bool VgpuVideoDescriptor::put8(uint32_t offset, uint8_t value) {
  if (!room(offset, 1)) [[unlikely]] return false;
  raw_[offset] = value;
  return true;
}

bool VgpuVideoDescriptor::put16(uint32_t offset, uint16_t value) {
  if (!room(offset, 2)) [[unlikely]] return false;
  raw_[offset] = static_cast<uint8_t>(value);
  raw_[offset + 1] = static_cast<uint8_t>(value >> 8);
  return true;
}

bool VgpuVideoDescriptor::put32(uint32_t offset, uint32_t value) {
  if (!room(offset, 4)) [[unlikely]] return false;
  for (uint32_t i = 0; i < 4; ++i) raw_[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  return true;
}

bool VgpuVideoDescriptor::put_bytes(uint32_t offset, ConstByteView value) {
  if (value.empty()) return offset <= bytes_;
  if (offset > bytes_ || bytes_ - offset < value.size()) [[unlikely]] return false;
  ByteView(raw_).subview(offset, value.size()).copy_from(value);
  return true;
}

bool VgpuVideoDescriptor::put_field(uint32_t word_offset, video::Field field, uint32_t value) {
  if (field.width == 0 || field.width > 32 || field.shift > 32 - field.width) [[unlikely]] return false;
  const uint32_t limit = field.width >= 32 ? 0xffffffffu : (1u << field.width) - 1u;
  if (value > limit || !room(word_offset, 4)) [[unlikely]] return false;
  const uint32_t word = (get32(word_offset) & ~field.mask()) | field.put(value);
  return put32(word_offset, word);
}

bool VgpuVideoDescriptor::put32_at(uint32_t offset, uint32_t stride, uint32_t count, uint32_t index, uint32_t value) {
  if (index >= count || stride < 4 || (index != 0 && stride > (UINT32_MAX - offset) / index)) [[unlikely]] return false;
  return put32(offset + index * stride, value);
}

uint32_t VgpuVideoDescriptor::get32(uint32_t offset) const {
  if (!room(offset, 4)) [[unlikely]] return 0;
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{raw_[offset + i]} << (8 * i);
  return v;
}

uint8_t VgpuVideoDescriptor::get8(uint32_t offset) const { return offset < bytes_ ? raw_[offset] : 0; }

Optional<VgpuVideoFeedback> vgpu_video_encode_feedback(ConstByteView bytes) {
  if (bytes.size() < video::VideoEncodeFeedback::kBytes) [[unlikely]] return {};
  VgpuVideoFeedback out;
  out.stat = bytes[video::VideoEncodeFeedback::kStat];
  for (uint32_t i = 0; i < 4; ++i) out.coded_size |= uint32_t{bytes[video::VideoEncodeFeedback::kCodedSize + i]} << (8 * i);
  if (out.stat > video::kVideoEncodeStatFailure) [[unlikely]] return {};
  return out;
}

// ---------------------------------------------------------------- the stream's video commands

VgpuVirglStatus VgpuVirglStream::create_video_codec(const VgpuVirglVideoCodec& codec) {
  if (codec.handle == 0 || !vgpu_video_codec_accepted(codec.profile, codec.entrypoint, codec.chroma_format) || codec.width == 0 ||
      codec.height == 0) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  if (caps_.video_caps_count() == 0) [[unlikely]] return VgpuVirglStatus::Unsupported;
  const Optional<VgpuVirglVideoCaps> entry = vgpu_video_find_caps(caps_, codec.profile, codec.entrypoint);
  if (!entry.has_value()) [[unlikely]] return VgpuVirglStatus::Unsupported;
  const VgpuVirglVideoCaps& c = entry.value();
  if ((c.max_width != 0 && codec.width > c.max_width) || (c.max_height != 0 && codec.height > c.max_height)) [[unlikely]]
    return VgpuVirglStatus::Unsupported;
  // Section 16: 8 dwords (with max_references) only for a host of feature-check version 14 or newer.
  const bool max_ref = caps_.host_feature_check_version() >= kVideoCodecMaxRefVersion;
  const uint32_t n = max_ref ? kCreateVideoCodecMaxRef : kCreateVideoCodecMinSize;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdCreateVideoCodec, 0, n, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kCreateVideoCodecHandle - 1] = codec.handle;
  p[kCreateVideoCodecProfile - 1] = codec.profile;
  p[kCreateVideoCodecEntrypoint - 1] = codec.entrypoint;
  p[kCreateVideoCodecChromaFmt - 1] = codec.chroma_format;
  p[kCreateVideoCodecLevel - 1] = codec.level;
  p[kCreateVideoCodecWidth - 1] = codec.width;
  p[kCreateVideoCodecHeight - 1] = codec.height;
  if (max_ref) p[kCreateVideoCodecMaxRef - 1] = codec.max_references;
  return status;
}

VgpuVirglStatus VgpuVirglStream::destroy_video_codec(uint32_t handle) {
  if (handle == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  return single(kCcmdDestroyVideoCodec, handle);
}

VgpuVirglStatus VgpuVirglStream::create_video_buffer(uint32_t handle, uint32_t format, uint32_t width, uint32_t height,
                                                     ArrayView<const uint32_t> planes) {
  if (handle == 0 || format == 0 || format >= wire::virgl_caps::kFormatMax || width == 0 || height == 0 || planes.empty() ||
      planes.size() > VgpuVirglVideo::kMaxPlanes) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  for (uint32_t plane : planes)
    if (plane == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const uint32_t n = kCreateVideoBufferResBase - 1 + static_cast<uint32_t>(planes.size());
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdCreateVideoBuffer, 0, n, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kCreateVideoBufferHandle - 1] = handle;
  p[kCreateVideoBufferFormat - 1] = format;
  p[kCreateVideoBufferWidth - 1] = width;
  p[kCreateVideoBufferHeight - 1] = height;
  for (uint32_t i = 0; i < planes.size(); ++i) p[kCreateVideoBufferResBase - 1 + i] = planes[i];
  return status;
}

VgpuVirglStatus VgpuVirglStream::destroy_video_buffer(uint32_t handle) {
  if (handle == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  return single(kCcmdDestroyVideoBuffer, handle);
}

VgpuVirglStatus VgpuVirglStream::begin_frame(uint32_t codec, uint32_t buffer) {
  if (codec == 0 || buffer == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdBeginFrame, 0, kBeginFrameMinSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kBeginFrameCdcHandle - 1] = codec;
  p[kBeginFrameTgtHandle - 1] = buffer;
  return status;
}

VgpuVirglStatus VgpuVirglStream::decode_bitstream(uint32_t codec, uint32_t buffer, uint32_t descriptor, uint32_t bitstream, uint32_t bytes) {
  if (codec == 0 || buffer == 0 || descriptor == 0 || bitstream == 0 || bytes == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdDecodeBitstream, 0, kDecodeBsMinSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kDecodeBsCdcHandle - 1] = codec;
  p[kDecodeBsTgtHandle - 1] = buffer;
  p[kDecodeBsDscHandle - 1] = descriptor;
  p[kDecodeBsBufHandle - 1] = bitstream;
  p[kDecodeBsBufSize - 1] = bytes;
  return status;
}

VgpuVirglStatus VgpuVirglStream::encode_bitstream(uint32_t codec, uint32_t source, uint32_t destination, uint32_t descriptor,
                                                  uint32_t feedback) {
  if (codec == 0 || source == 0 || destination == 0 || descriptor == 0 || feedback == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdEncodeBitstream, 0, kEncodeBsMinSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kEncodeBsCdcHandle - 1] = codec;
  p[kEncodeBsSrcHandle - 1] = source;
  p[kEncodeBsDestHandle - 1] = destination;
  p[kEncodeBsDescHandle - 1] = descriptor;
  p[kEncodeBsFeedHandle - 1] = feedback;
  return status;
}

VgpuVirglStatus VgpuVirglStream::end_frame(uint32_t codec, uint32_t buffer) {
  if (codec == 0 || buffer == 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  VgpuVirglStatus status;
  const ArrayView<uint32_t> p = open(kCcmdEndFrame, 0, kEndFrameMinSize, &status);
  if (status != VgpuVirglStatus::Ok) return status;
  p[kEndFrameCdcHandle - 1] = codec;
  p[kEndFrameTgtHandle - 1] = buffer;
  return status;
}

// ---------------------------------------------------------------- the section 13 sequence

VgpuVirglVideo::Codec* VgpuVirglVideo::find_codec(uint32_t handle) {
  if (handle == 0) return nullptr;
  for (Codec& c : codecs_)
    if (c.handle == handle) return &c;
  return nullptr;
}

const VgpuVirglVideo::Codec* VgpuVirglVideo::find_codec(uint32_t handle) const {
  if (handle == 0) return nullptr;
  for (const Codec& c : codecs_)
    if (c.handle == handle) return &c;
  return nullptr;
}

int32_t VgpuVirglVideo::find_buffer(uint32_t handle) const {
  if (handle == 0) return -1;
  for (uint32_t i = 0; i < kMaxBuffers; ++i)
    if (buffers_[i] == handle) return static_cast<int32_t>(i);
  return -1;
}

bool VgpuVirglVideo::frame_open(uint32_t codec) const {
  const Codec* c = find_codec(codec);
  return c != nullptr && c->frame_buffer != 0;
}

uint32_t VgpuVirglVideo::codecs() const {
  uint32_t n = 0;
  for (const Codec& c : codecs_) n += c.handle != 0;
  return n;
}

uint32_t VgpuVirglVideo::buffers() const {
  uint32_t n = 0;
  for (uint32_t b : buffers_) n += b != 0;
  return n;
}

VgpuVirglStatus VgpuVirglVideo::create_codec(const VgpuVirglVideoCodec& codec) {
  if (codec.handle == 0 || find_codec(codec.handle) != nullptr) [[unlikely]] return VgpuVirglStatus::BadArgument;
  Codec* slot = find_codec_slot();
  if (slot == nullptr) [[unlikely]] return VgpuVirglStatus::Full;
  const VgpuVirglStatus status = stream_.create_video_codec(codec);
  if (status != VgpuVirglStatus::Ok) return status;
  *slot = Codec{codec.handle, codec.profile, codec.entrypoint, 0, false};
  return status;
}

VgpuVirglVideo::Codec* VgpuVirglVideo::find_codec_slot() {
  for (Codec& c : codecs_)
    if (c.handle == 0) return &c;
  return nullptr;
}

VgpuVirglStatus VgpuVirglVideo::destroy_codec(uint32_t handle) {
  Codec* c = find_codec(handle);
  if (c == nullptr || c->frame_buffer != 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const VgpuVirglStatus status = stream_.destroy_video_codec(handle);
  if (status == VgpuVirglStatus::Ok) *c = Codec();
  return status;
}

VgpuVirglStatus VgpuVirglVideo::create_buffer(uint32_t handle, uint32_t format, uint32_t width, uint32_t height,
                                              ArrayView<const uint32_t> planes) {
  if (handle == 0 || find_buffer(handle) >= 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const int32_t slot = find_buffer_slot();
  if (slot < 0) [[unlikely]] return VgpuVirglStatus::Full;
  const VgpuVirglStatus status = stream_.create_video_buffer(handle, format, width, height, planes);
  if (status == VgpuVirglStatus::Ok) buffers_[slot] = handle;
  return status;
}

int32_t VgpuVirglVideo::find_buffer_slot() const {
  for (uint32_t i = 0; i < kMaxBuffers; ++i)
    if (buffers_[i] == 0) return static_cast<int32_t>(i);
  return -1;
}

VgpuVirglStatus VgpuVirglVideo::destroy_buffer(uint32_t handle) {
  const int32_t index = find_buffer(handle);
  if (index < 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  for (const Codec& c : codecs_)
    if (c.handle != 0 && c.frame_buffer == handle) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const VgpuVirglStatus status = stream_.destroy_video_buffer(handle);
  if (status == VgpuVirglStatus::Ok) buffers_[index] = 0;
  return status;
}

VgpuVirglStatus VgpuVirglVideo::begin_frame(uint32_t codec, uint32_t buffer) {
  Codec* c = find_codec(codec);
  if (c == nullptr || c->frame_buffer != 0 || find_buffer(buffer) < 0) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const VgpuVirglStatus status = stream_.begin_frame(codec, buffer);
  if (status == VgpuVirglStatus::Ok) {
    c->frame_buffer = buffer;
    c->worked = false;
  }
  return status;
}

VgpuVirglStatus VgpuVirglVideo::decode(uint32_t codec, uint32_t buffer, uint32_t descriptor_resource, uint32_t bitstream_resource,
                                       uint32_t bitstream_bytes) {
  Codec* c = find_codec(codec);
  if (c == nullptr || c->frame_buffer == 0 || c->frame_buffer != buffer ||
      c->entrypoint != static_cast<uint32_t>(video::Entrypoint::kHostBitstream)) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  const VgpuVirglStatus status = stream_.decode_bitstream(codec, buffer, descriptor_resource, bitstream_resource, bitstream_bytes);
  if (status == VgpuVirglStatus::Ok) c->worked = true;
  return status;
}

VgpuVirglStatus VgpuVirglVideo::encode(uint32_t codec, uint32_t source, uint32_t destination_resource, uint32_t descriptor_resource,
                                       uint32_t feedback_resource) {
  Codec* c = find_codec(codec);
  if (c == nullptr || c->frame_buffer == 0 || c->frame_buffer != source ||
      c->entrypoint != static_cast<uint32_t>(video::Entrypoint::kHostEncode)) [[unlikely]]
    return VgpuVirglStatus::BadArgument;
  const VgpuVirglStatus status = stream_.encode_bitstream(codec, source, destination_resource, descriptor_resource, feedback_resource);
  if (status == VgpuVirglStatus::Ok) c->worked = true;
  return status;
}

VgpuVirglStatus VgpuVirglVideo::end_frame(uint32_t codec, uint32_t buffer) {
  Codec* c = find_codec(codec);
  if (c == nullptr || c->frame_buffer == 0 || c->frame_buffer != buffer) [[unlikely]] return VgpuVirglStatus::BadArgument;
  const VgpuVirglStatus status = stream_.end_frame(codec, buffer);
  if (status == VgpuVirglStatus::Ok) c->frame_buffer = 0;
  return status;
}

}  // namespace hardware::virtio_gpu
