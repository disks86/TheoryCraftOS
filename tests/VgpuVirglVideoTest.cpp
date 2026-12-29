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

// virgl video (VgpuVirglVideo) of docs/Hardware/Virtual/VirtioGpu.md section 13, the VirglVideo companion and the section 16 rows: both
// numberings of the profile, entrypoint and chroma enumerations (the tables written out here from the document), the host's codec checks,
// the codec families, the golden dwords of the eight video commands (CREATE_VIDEO_CODEC with 7 dwords below feature-check version 14 and
// 8 from it), the caps gating (no video caps, no entry for the profile, a size beyond the entry), the section 13 order kept by
// VgpuVirglVideo, picture descriptors at the companion's offsets (written here from the document's tables), and the encode feedback under
// truncation and every bit flip.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirglVideo.hpp"

using namespace hardware;
using namespace hardware::virtio_gpu;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using S = VgpuVirglStatus;

constexpr uint32_t hdr(uint32_t op, uint32_t len) { return op | (len << 16); }

struct CapsEntry {
  uint32_t profile, entrypoint, max_width, max_height;
};

// A v2 caps blob (VirglCaps companion: num_video_caps at 0x358, video_caps[32] of 16 bytes at 0x35c, host_feature_check_version at 0x22c).
VgpuVirglCaps make_caps(const std::vector<CapsEntry>& entries, uint32_t feature_version) {
  std::vector<uint8_t> b(1408, 0);
  auto put = [&](size_t o, uint32_t v) { memcpy(&b[o], &v, 4); };
  put(0x000, 2);
  put(0x22c, feature_version);
  put(0x358, static_cast<uint32_t>(entries.size()));
  for (size_t i = 0; i < entries.size(); ++i) {
    const size_t at = 0x35c + 16 * i;
    put(at, entries[i].profile | (entries[i].entrypoint << 8) | (51u << 16));
    put(at + 4, entries[i].max_width | (entries[i].max_height << 16));
    put(at + 8, 0);
    put(at + 12, 1u << 1);   // supports_progressive
  }
  VgpuVirglCaps caps;
  if (caps.parse(2, ConstByteView(b.data(), b.size())) != VgpuCapsetParse::Ok) ++g_failed;
  return caps;
}

std::vector<uint32_t> body(VgpuVirglStream& s) {
  const ArrayView<const uint32_t> w = s.finish(true);
  std::vector<uint32_t> out;
  for (uint64_t i = 2; i < w.size(); ++i) out.push_back(w[i]);   // after SET_SUB_CTX (no transfer area: no TRANSFER capability)
  return out;
}

// ---------------------------------------------------------------- numbering

struct Row {
  int mesa, host;
};

void test_numbering() {
  // pipe_video_profile, the companion's table: Mesa, host (-1: absent on that side).
  const Row profiles[] = {{1, 1},   {2, 2},   {3, 3},   {4, 6},   {5, 7},   {6, 8},   {7, 9},   {8, 10},  {9, 11},  {10, 12},
                          {11, 13}, {12, 14}, {13, 15}, {14, 16}, {15, 17}, {16, 18}, {17, 19}, {18, 20}, {19, -1}, {20, -1},
                          {21, -1}, {22, 21}, {23, 22}, {24, 23}, {25, 24}, {26, 25}, {27, -1}, {-1, 4},  {-1, 5}};
  for (const Row& r : profiles) {
    if (r.mesa >= 0) {
      const Optional<uint32_t> h = vgpu_video_profile_to_host(static_cast<uint32_t>(r.mesa));
      CHECK(h.has_value() == (r.host >= 0));
      if (h.has_value()) CHECK(h.value() == static_cast<uint32_t>(r.host));
    }
    if (r.host >= 0) {
      const Optional<uint32_t> m = vgpu_video_profile_to_mesa(static_cast<uint32_t>(r.host));
      CHECK(m.has_value() == (r.mesa >= 0));
      if (m.has_value()) CHECK(m.value() == static_cast<uint32_t>(r.mesa));
      CHECK(vgpu_video_host_profile_name(static_cast<uint32_t>(r.host)) != nullptr);
    }
  }
  // UNKNOWN and MAX are no profile; numbers past MAX neither.
  CHECK(!vgpu_video_profile_to_host(0).has_value() && !vgpu_video_profile_to_host(28).has_value() && !vgpu_video_profile_to_host(29).has_value());
  CHECK(!vgpu_video_profile_to_mesa(0).has_value() && !vgpu_video_profile_to_mesa(26).has_value() && !vgpu_video_profile_to_mesa(200).has_value());
  // Section 16's example: Mesa's H.264 High (11) is the host's H.264 Main; the unit sends the host's 13 for High.
  CHECK(vgpu_video_profile_to_host(11).value() == 13 && vgpu_video_profile_to_mesa(11).value() == 9);
  CHECK(strcmp(vgpu_video_host_profile_name(13), "MPEG4_AVC_HIGH") == 0 && strcmp(vgpu_video_host_profile_name(4), "MPEG4_SIMPLE") == 0);
  CHECK(vgpu_video_host_profile_name(30) == nullptr);

  // pipe_video_entrypoint: equal up to ENCODE; PROCESSING (Mesa 5) has no host value.
  for (uint32_t e = 0; e <= 4; ++e) CHECK(vgpu_video_entrypoint_to_host(e).value() == e && vgpu_video_entrypoint_to_mesa(e).value() == e);
  CHECK(!vgpu_video_entrypoint_to_host(5).has_value() && !vgpu_video_entrypoint_to_mesa(5).has_value());

  // pipe_video_chroma_format: NONE 0/5, 400 1/0, 420 2/1, 422 3/2, 440 4/4, 444 5/3. Mesa's 4:2:0 (2) is the host's 4:2:2.
  const Row chroma[] = {{0, 5}, {1, 0}, {2, 1}, {3, 2}, {4, 4}, {5, 3}};
  for (const Row& r : chroma) {
    CHECK(vgpu_video_chroma_to_host(static_cast<uint32_t>(r.mesa)).value() == static_cast<uint32_t>(r.host));
    CHECK(vgpu_video_chroma_to_mesa(static_cast<uint32_t>(r.host)).value() == static_cast<uint32_t>(r.mesa));
  }
  CHECK(!vgpu_video_chroma_to_host(6).has_value() && !vgpu_video_chroma_to_mesa(6).has_value());
}

void test_host_checks() {
  // Profile UNKNOWN or >= 26, entrypoint UNKNOWN or > ENCODE (4), chroma >= NONE (5) are refused by the host.
  CHECK(vgpu_video_codec_accepted(13, 1, 1));
  CHECK(!vgpu_video_codec_accepted(0, 1, 1) && !vgpu_video_codec_accepted(26, 1, 1) && vgpu_video_codec_accepted(25, 1, 1));
  CHECK(!vgpu_video_codec_accepted(13, 0, 1) && !vgpu_video_codec_accepted(13, 5, 1) && vgpu_video_codec_accepted(13, 4, 1));
  CHECK(!vgpu_video_codec_accepted(13, 1, 5) && vgpu_video_codec_accepted(13, 1, 4) && vgpu_video_codec_accepted(13, 1, 0));
  // Families by the host's numbers.
  CHECK(vgpu_video_codec_kind(1) == VgpuVideoCodecKind::Mpeg12 && vgpu_video_codec_kind(3) == VgpuVideoCodecKind::Mpeg12);
  CHECK(vgpu_video_codec_kind(4) == VgpuVideoCodecKind::Mpeg4 && vgpu_video_codec_kind(5) == VgpuVideoCodecKind::Mpeg4);
  CHECK(vgpu_video_codec_kind(6) == VgpuVideoCodecKind::Vc1 && vgpu_video_codec_kind(8) == VgpuVideoCodecKind::Vc1);
  CHECK(vgpu_video_codec_kind(9) == VgpuVideoCodecKind::H264 && vgpu_video_codec_kind(16) == VgpuVideoCodecKind::H264);
  CHECK(vgpu_video_codec_kind(17) == VgpuVideoCodecKind::H265 && vgpu_video_codec_kind(21) == VgpuVideoCodecKind::H265);
  CHECK(vgpu_video_codec_kind(22) == VgpuVideoCodecKind::Mjpeg);
  CHECK(vgpu_video_codec_kind(23) == VgpuVideoCodecKind::Vp9 && vgpu_video_codec_kind(24) == VgpuVideoCodecKind::Vp9);
  CHECK(vgpu_video_codec_kind(25) == VgpuVideoCodecKind::Av1);
  CHECK(vgpu_video_codec_kind(0) == VgpuVideoCodecKind::None && vgpu_video_codec_kind(26) == VgpuVideoCodecKind::None);
}

// ---------------------------------------------------------------- commands

void test_commands() {
  DmaArena memory;
  const std::vector<CapsEntry> entries = {{13, 1, 1920, 1088}, {13, 4, 1920, 1088}, {17, 1, 4096, 2304}};
  {
    // Feature-check version 13: CREATE_VIDEO_CODEC without the maximum reference count (7 dwords).
    const VgpuVirglCaps caps = make_caps(entries, 13);
    VgpuVirglStream s(memory, caps, 1);
    CHECK(s.initialize());
    VgpuVirglVideoCodec c{5, 13, 1, 1, 41, 1920, 1080, 16};
    CHECK(s.create_video_codec(c) == S::Ok);
    const std::vector<uint32_t> w = body(s);
    const std::vector<uint32_t> want = {hdr(53, 7), 5, 13, 1, 1, 41, 1920, 1080};
    CHECK(w == want);
  }
  {
    const VgpuVirglCaps caps = make_caps(entries, 14);
    VgpuVirglStream s(memory, caps, 1);
    CHECK(s.initialize());
    VgpuVirglVideoCodec c{5, 13, 1, 1, 41, 1920, 1080, 16};
    CHECK(s.create_video_codec(c) == S::Ok);
    const uint32_t planes[3] = {20, 21, 22};
    CHECK(s.create_video_buffer(7, 0xb1, 1920, 1088, ArrayView<const uint32_t>(planes, 2)) == S::Ok);
    CHECK(s.begin_frame(5, 7) == S::Ok);
    CHECK(s.decode_bitstream(5, 7, 30, 31, 4096) == S::Ok);
    CHECK(s.end_frame(5, 7) == S::Ok);
    CHECK(s.encode_bitstream(6, 7, 40, 41, 42) == S::Ok);
    CHECK(s.destroy_video_buffer(7) == S::Ok);
    CHECK(s.destroy_video_codec(5) == S::Ok);
    const std::vector<uint32_t> w = body(s);
    const std::vector<uint32_t> want = {hdr(53, 8), 5, 13, 1, 1, 41, 1920, 1080, 16,
                                        hdr(55, 6), 7, 0xb1, 1920, 1088, 20, 21,
                                        hdr(57, 2), 5, 7,
                                        hdr(59, 5), 5, 7, 30, 31, 4096,
                                        hdr(61, 2), 5, 7,
                                        hdr(60, 5), 6, 7, 40, 41, 42,
                                        hdr(56, 1), 7,
                                        hdr(54, 1), 5};
    CHECK(w == want);
    const ArrayView<const uint32_t> all = s.finish(true);
    CHECK(VgpuVirglStream::check(all).ok);
    // Shape and value checks.
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{0, 13, 1, 1, 0, 64, 64, 0}) == S::BadArgument);    // handle 0
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 0, 1, 1, 0, 64, 64, 0}) == S::BadArgument);     // UNKNOWN profile
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 26, 1, 1, 0, 64, 64, 0}) == S::BadArgument);    // the host's MAX
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 13, 5, 1, 0, 64, 64, 0}) == S::BadArgument);    // above ENCODE
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 13, 1, 5, 0, 64, 64, 0}) == S::BadArgument);    // chroma NONE
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 13, 1, 1, 0, 0, 64, 0}) == S::BadArgument);     // no size
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 9, 1, 1, 0, 64, 64, 0}) == S::Unsupported);     // no caps entry for AVC baseline
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 17, 4, 1, 0, 64, 64, 0}) == S::Unsupported);    // HEVC: decode only
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 13, 1, 1, 0, 1921, 64, 0}) == S::Unsupported);  // wider than the entry
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 13, 1, 1, 0, 64, 1089, 0}) == S::Unsupported);  // taller
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{8, 17, 1, 1, 0, 4096, 2304, 0}) == S::Ok);
    CHECK(s.create_video_buffer(9, 0xb1, 64, 64, ArrayView<const uint32_t>()) == S::BadArgument);
    const uint32_t four[4] = {1, 2, 3, 4};
    CHECK(s.create_video_buffer(9, 0xb1, 64, 64, ArrayView<const uint32_t>(four, 4)) == S::BadArgument);
    const uint32_t zero[2] = {1, 0};
    CHECK(s.create_video_buffer(9, 0xb1, 64, 64, ArrayView<const uint32_t>(zero, 2)) == S::BadArgument);
    CHECK(s.create_video_buffer(9, 0, 64, 64, ArrayView<const uint32_t>(planes, 1)) == S::BadArgument);
    CHECK(s.create_video_buffer(9, 482, 64, 64, ArrayView<const uint32_t>(planes, 1)) == S::BadArgument);   // >= VIRGL_FORMAT_MAX
    CHECK(s.create_video_buffer(9, 0xb1, 0, 64, ArrayView<const uint32_t>(planes, 1)) == S::BadArgument);
    CHECK(s.create_video_buffer(9, 0xb1, 64, 64, ArrayView<const uint32_t>(planes, 3)) == S::Ok);
    CHECK(s.begin_frame(0, 1) == S::BadArgument && s.begin_frame(1, 0) == S::BadArgument);
    CHECK(s.decode_bitstream(1, 2, 3, 4, 0) == S::BadArgument && s.decode_bitstream(1, 2, 0, 4, 9) == S::BadArgument);
    CHECK(s.encode_bitstream(1, 2, 3, 4, 0) == S::BadArgument && s.encode_bitstream(0, 2, 3, 4, 5) == S::BadArgument);
    CHECK(s.end_frame(1, 0) == S::BadArgument && s.destroy_video_codec(0) == S::BadArgument && s.destroy_video_buffer(0) == S::BadArgument);
  }
  {
    // A host without video support reports no video caps: every video command is refused before it is encoded.
    const VgpuVirglCaps caps = make_caps({}, 14);
    VgpuVirglStream s(memory, caps, 1);
    CHECK(s.initialize());
    CHECK(s.create_video_codec(VgpuVirglVideoCodec{5, 13, 1, 1, 41, 64, 64, 0}) == S::Unsupported);
    CHECK(s.begin_frame(5, 7) == S::Unsupported && s.end_frame(5, 7) == S::Unsupported);
    CHECK(s.destroy_video_codec(5) == S::Unsupported);
    CHECK(s.empty());
  }
}

// ---------------------------------------------------------------- the section 13 order

void test_sequence() {
  DmaArena memory;
  const VgpuVirglCaps caps = make_caps({{13, 1, 1920, 1088}, {13, 4, 1920, 1088}}, 14);
  VgpuVirglStream s(memory, caps, 1);
  CHECK(s.initialize());
  VgpuVirglVideo v(s);
  const uint32_t planes[2] = {20, 21};
  const ArrayView<const uint32_t> p(planes, 2);
  CHECK(v.begin_frame(5, 7) == S::BadArgument);                                    // no codec
  CHECK(v.create_codec(VgpuVirglVideoCodec{5, 13, 1, 1, 41, 1920, 1080, 4}) == S::Ok);
  CHECK(v.create_codec(VgpuVirglVideoCodec{5, 13, 1, 1, 41, 1920, 1080, 4}) == S::BadArgument);   // the handle is in use
  CHECK(v.create_codec(VgpuVirglVideoCodec{6, 13, 4, 1, 41, 1920, 1080, 4}) == S::Ok);           // an encoder
  CHECK(v.create_codec(VgpuVirglVideoCodec{8, 9, 1, 1, 41, 64, 64, 4}) == S::Unsupported && v.codecs() == 2);
  CHECK(v.begin_frame(5, 7) == S::BadArgument);                                    // no buffer
  CHECK(v.create_buffer(7, 0xb1, 1920, 1088, p) == S::Ok && v.create_buffer(8, 0xb1, 1920, 1088, p) == S::Ok);
  CHECK(v.create_buffer(7, 0xb1, 1920, 1088, p) == S::BadArgument && v.buffers() == 2);
  CHECK(v.decode(5, 7, 30, 31, 100) == S::BadArgument);                            // no open frame
  CHECK(v.end_frame(5, 7) == S::BadArgument);
  CHECK(v.begin_frame(5, 7) == S::Ok && v.frame_open(5));
  CHECK(v.begin_frame(5, 8) == S::BadArgument);                                    // one frame at a time
  CHECK(v.decode(5, 8, 30, 31, 100) == S::BadArgument);                            // not the frame's buffer
  CHECK(v.encode(5, 7, 40, 41, 42) == S::BadArgument);                             // a decoder does not encode
  CHECK(v.destroy_buffer(7) == S::BadArgument && v.destroy_codec(5) == S::BadArgument);   // in use by the open frame
  CHECK(v.decode(5, 7, 30, 31, 100) == S::Ok);
  CHECK(v.end_frame(5, 8) == S::BadArgument);
  CHECK(v.end_frame(5, 7) == S::Ok && !v.frame_open(5));
  CHECK(v.begin_frame(6, 8) == S::Ok);
  CHECK(v.decode(6, 8, 30, 31, 100) == S::BadArgument);                            // an encoder does not decode
  CHECK(v.encode(6, 7, 40, 41, 42) == S::BadArgument);                             // the source is the frame's buffer
  CHECK(v.encode(6, 8, 40, 41, 42) == S::Ok && v.end_frame(6, 8) == S::Ok);
  CHECK(v.destroy_buffer(7) == S::Ok && v.destroy_buffer(7) == S::BadArgument && v.destroy_codec(5) == S::Ok && v.codecs() == 1);
  const std::vector<uint32_t> w = body(s);
  // Only the accepted commands reached the stream, in order.
  std::vector<uint32_t> ops;
  for (size_t i = 0; i < w.size(); i += 1 + (w[i] >> 16)) ops.push_back(w[i] & 0xff);
  const std::vector<uint32_t> want = {53, 53, 55, 55, 57, 59, 61, 57, 60, 61, 56, 54};
  CHECK(ops == want);
  // Capacity: 32 codecs.
  VgpuVirglStream s2(memory, caps, 1);
  CHECK(s2.initialize());
  VgpuVirglVideo v2(s2);
  for (uint32_t i = 1; i <= VgpuVirglVideo::kMaxCodecs; ++i) CHECK(v2.create_codec(VgpuVirglVideoCodec{i, 13, 1, 1, 41, 64, 64, 0}) == S::Ok);
  CHECK(v2.create_codec(VgpuVirglVideoCodec{100, 13, 1, 1, 41, 64, 64, 0}) == S::Full);
}

// ---------------------------------------------------------------- descriptors

uint32_t rd32(ConstByteView v, uint32_t at) {
  uint32_t x = 0;
  memcpy(&x, v.data() + at, 4);
  return x;
}

void test_descriptors() {
  // Sizes from the companion.
  CHECK(vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::H264) == 2624 && vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::H265) == 1648);
  CHECK(vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::Mpeg4) == 432 && vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::Mpeg12) == 464);
  CHECK(vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::Vc1) == 304 && vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::Mjpeg) == 2016);
  CHECK(vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::Av1) == 5132 && vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::Vp9) == 528);
  CHECK(vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::H264Encode) == 2556 &&
        vgpu_video_descriptor_bytes(VgpuVideoDescriptorKind::H265Encode) == 2204);
  VgpuVideoDescriptor d;
  CHECK(!d.begin(VgpuVideoDescriptorKind::H264, 17, 1));            // an HEVC profile for an H.264 descriptor
  CHECK(!d.begin(VgpuVideoDescriptorKind::H264, 13, 4));            // a decode descriptor with ENCODE
  CHECK(!d.begin(VgpuVideoDescriptorKind::H264Encode, 13, 1));      // an encode descriptor with BITSTREAM
  std::vector<uint8_t> key(257, 0xAA);
  CHECK(!d.begin(VgpuVideoDescriptorKind::H264, 13, 1, true, ConstByteView(key.data(), key.size())) && !d.started());
  CHECK(d.begin(VgpuVideoDescriptorKind::H264, 13, 1, true, ConstByteView(key.data(), 16)) && d.bytes() == 2624);
  ConstByteView v = d.view();
  // base: profile (u16 at 0), entry_point (0x002), protected_playback (0x003), decrypt_key (0x004), key_size (0x104).
  CHECK(v[0] == 13 && v[1] == 0 && v[2] == 1 && v[3] == 1 && v[4] == 0xAA && v[19] == 0xAA && v[20] == 0 && rd32(v, 0x104) == 16);
  // H.264: frame_num at 0x8f8, slice_count at 0x900, frame_num_list[16] (u32) at 0x9bc, is_reference at 0xa3c, pps.sps.level_idc at 0x108.
  CHECK(d.put32(0x8f8, 77) && d.put32(0x900, 3) && d.put8(0xa3c, 1) && d.put8(0x108, 41));
  CHECK(d.put32_at(0x9bc, 4, 16, 15, 0x1234) && !d.put32_at(0x9bc, 4, 16, 16, 1));
  v = d.view();
  CHECK(rd32(v, 0x8f8) == 77 && rd32(v, 0x900) == 3 && v[0xa3c] == 1 && v[0x108] == 41 && rd32(v, 0x9bc + 60) == 0x1234);
  CHECK(!d.put32(0x8f9, 1));                 // misaligned
  CHECK(!d.put32(2624, 1) && !d.put32(2621, 1) && !d.put8(2624, 1) && d.put8(2623, 1));   // the last byte is 0xa3f
  CHECK(!d.put16(0xa3f, 1) && !d.put_bytes(2620, ConstByteView(key.data(), 5)) && d.put_bytes(2620, ConstByteView(key.data(), 4)));
  // VP9: pic_fields word at 0x14c (frame_type bit 2, mcomp_filter_type bits 9:7, frame_context_idx bits 15:14).
  CHECK(d.begin(VgpuVideoDescriptorKind::Vp9, 23, 1) && d.bytes() == 528);
  CHECK(d.put_field(0x14c, wire::virgl_video::Field{2, 1}, 1) && d.put_field(0x14c, wire::virgl_video::Field{7, 3}, 5));
  CHECK(d.put_field(0x14c, wire::virgl_video::Field{14, 2}, 3) && d.get32(0x14c) == ((1u << 2) | (5u << 7) | (3u << 14)));
  CHECK(!d.put_field(0x14c, wire::virgl_video::Field{2, 1}, 2) && d.get32(0x14c) == ((1u << 2) | (5u << 7) | (3u << 14)));
  CHECK(d.put_field(0x14c, wire::virgl_video::Field{7, 3}, 0) && d.get32(0x14c) == ((1u << 2) | (3u << 14)));
  CHECK(!d.put_field(0x14e, wire::virgl_video::Field{0, 1}, 1) && !d.put_field(0x14c, wire::virgl_video::Field{31, 2}, 1));
  // The generated field positions match the document's rows.
  CHECK(wire::virgl_video::Vp9PictureDesc::kPictureParameterPicFieldsMcompFilterTypeField.shift == 7 &&
        wire::virgl_video::Vp9PictureDesc::kPictureParameterPicFieldsMcompFilterTypeField.width == 3);
  CHECK(wire::virgl_video::Av1PictureDesc::kPictureParameterLoopFilterInfoFieldsSharpnessLevel == 0x5b0 &&
        wire::virgl_video::Av1PictureDesc::kPictureParameterLoopFilterInfoFieldsSharpnessLevelField.shift == 16);
  CHECK(wire::virgl_video::H265EncPictureDesc::kQualityModes == 0x888 && wire::virgl_video::H264EncPictureDesc::kSlicesDescriptors == 0x3f4);
  CHECK(wire::virgl_video::MjpegPictureDesc::kHuffmanTableTableElementBytes == 208);
  // AV1: the largest member, sharpness_level bits 18:16 of the word at 0x5b0.
  CHECK(d.begin(VgpuVideoDescriptorKind::Av1, 25, 1) && d.bytes() == 5132);
  CHECK(d.put_field(0x5b0, wire::virgl_video::Field{16, 3}, 7) && d.get32(0x5b0) == (7u << 16) && d.put16(0x1408, 256));
  // Encoders.
  CHECK(d.begin(VgpuVideoDescriptorKind::H264Encode, 13, 4) && d.bytes() == 2556 && d.put32(0x3f0, 2) && d.put8(0x9f4, 1));
  CHECK(d.begin(VgpuVideoDescriptorKind::H265Encode, 17, 4) && d.bytes() == 2204 && d.put8(0x898, 2) && !d.put8(2204, 0));
  CHECK(d.begin(VgpuVideoDescriptorKind::Mpeg4, 4, 1) && d.begin(VgpuVideoDescriptorKind::Mpeg12, 2, 1) && d.begin(VgpuVideoDescriptorKind::Vc1, 8, 1));
  CHECK(d.begin(VgpuVideoDescriptorKind::Mjpeg, 22, 1) && !d.begin(VgpuVideoDescriptorKind::Mpeg4, 1, 1));
}

void test_feedback() {
  const uint8_t good[8] = {2, 0, 0, 0, 0x34, 0x12, 0, 0};
  const Optional<VgpuVideoFeedback> f = vgpu_video_encode_feedback(ConstByteView(good, 8));
  CHECK(f.has_value() && f.value().stat == 2 && f.value().coded_size == 0x1234);
  for (uint32_t n = 0; n < 8; ++n) CHECK(!vgpu_video_encode_feedback(ConstByteView(good, n)).has_value());
  for (uint32_t bit = 0; bit < 64; ++bit) {
    uint8_t b[8];
    memcpy(b, good, 8);
    b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const Optional<VgpuVideoFeedback> g = vgpu_video_encode_feedback(ConstByteView(b, 8));
    CHECK(g.has_value() == (b[0] <= 3));
    if (g.has_value()) {
      uint32_t coded = 0;
      memcpy(&coded, b + 4, 4);
      CHECK(g.value().stat == b[0] && g.value().coded_size == coded);
    }
  }
}

}  // namespace

int main() {
  test_numbering();
  test_host_checks();
  test_commands();
  test_sequence();
  test_descriptors();
  test_feedback();
  if (g_failed) {
    printf("VgpuVirglVideoTest: %d failed\n", g_failed);
    return 1;
  }
  printf("VgpuVirglVideoTest: all passed\n");
  return 0;
}
