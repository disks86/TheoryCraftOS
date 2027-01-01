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

#include "Video/IvfFile.hpp"
#include "Hardware/VideoCodec/Software/Av1BitReader.hpp"
#include "Utility/ArrayView.hpp"

namespace media {

namespace {

constexpr uint64_t kHeaderBytes = 32;
constexpr uint64_t kFrameHeaderBytes = 12;
constexpr uint64_t kMaxSamples = 1u << 22;
constexpr uint64_t kProbeBytes = 4096;

uint32_t le16(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8); }
uint32_t le32(const uint8_t* p) { return le16(p) | (le16(p + 2) << 16); }
uint64_t le64(const uint8_t* p) { return uint64_t{le32(p)} | (uint64_t{le32(p + 4)} << 32); }

bool tag_is(const uint8_t* p, const char* tag) { return p[0] == static_cast<uint8_t>(tag[0]) && p[1] == static_cast<uint8_t>(tag[1]) && p[2] == static_cast<uint8_t>(tag[2]) && p[3] == static_cast<uint8_t>(tag[3]); }

// Converts an IVF timestamp (in units of numerator / denominator seconds) to microseconds.
bool timestamp_us(uint64_t pts, uint32_t denominator, uint32_t numerator, int64_t* out) {
  if (denominator == 0 || numerator == 0) return false;
  const __int128 value = static_cast<__int128>(pts) * numerator * 1000000 / denominator;
  if (value < 0 || value > static_cast<__int128>(INT64_MAX)) return false;
  *out = static_cast<int64_t>(value);
  return true;
}

// VP8: the first bit of the frame header is frame_type (0 = key frame).
bool vp8_keyframe(ConstByteView data) { return !data.empty() && (data[0] & 1) == 0; }

// VP9: read just enough of the uncompressed header to reach frame_type. A superframe's first subframe starts at byte 0.
bool vp9_keyframe(ConstByteView data) {
  if (data.empty()) return false;
  hardware::av1::BitReader br(data);
  if (br.bits(2) != 2) return false;
  unsigned profile = br.bit();
  profile |= br.bit() << 1;
  if (profile > 2) profile += br.bit();
  if (profile >= 4 || br.error()) return false;
  if (br.bit() != 0) return false;  // show_existing_frame
  const unsigned frame_type = br.bit();
  return !br.error() && frame_type == 0;
}

// AV1: walk the OBUs at the front of the temporal unit and read the frame header's frame_type. The sequence header
// gives reduced_still_picture_header, which is the only sequence field the frame type depends on.
bool av1_keyframe(ConstByteView data, bool* have_sequence, bool* reduced_still) {
  uint64_t at = 0;
  while (at < data.size()) {
    const uint8_t header = data[at++];
    if (header & 0x80) [[unlikely]] return false;  // obu_forbidden_bit
    const unsigned type = (header >> 3) & 0x0F;
    const bool has_extension = (header & 0x04) != 0;
    const bool has_size = (header & 0x02) != 0;
    if (has_extension) {
      if (at >= data.size()) return false;
      ++at;
    }
    uint64_t size = data.size() - at;
    if (has_size) {
      uint64_t value = 0;
      unsigned shift = 0;
      bool done = false;
      for (unsigned i = 0; i < 8; ++i) {
        if (at >= data.size()) return false;
        const uint8_t b = data[at++];
        value |= static_cast<uint64_t>(b & 0x7F) << shift;
        if ((b & 0x80) == 0) {
          done = true;
          break;
        }
        shift += 7;
      }
      if (!done) return false;
      size = value;
    }
    if (size > data.size() - at) size = data.size() - at;  // only the front of the packet is needed
    const ConstByteView payload = data.subview(at, size);

    if (type == 1) {  // OBU_SEQUENCE_HEADER: profile (3), still_picture (1), reduced_still_picture_header (1)
      if (payload.empty()) return false;
      hardware::av1::BitReader br(payload);
      const unsigned profile = br.bits(3);
      (void)br.bit();  // still_picture
      const bool reduced = br.bit() != 0;
      if (profile > 2 || br.error()) return false;
      *reduced_still = reduced;
      *have_sequence = true;
    } else if (type == 3 || type == 6) {  // OBU_FRAME_HEADER or OBU_FRAME
      if (!*have_sequence) return false;
      if (payload.empty()) return false;
      hardware::av1::BitReader br(payload);
      if (*reduced_still) return true;  // frame_type is implicitly KEY
      if (br.bit() != 0) return false;  // show_existing_frame
      const unsigned frame_type = br.bits(2);
      return !br.error() && frame_type == 0;
    } else if (type == 7) {  // OBU_REDUNDANT_FRAME_HEADER: belongs to the frame that follows
    }
    at += size;
  }
  return false;
}

}  // namespace

bool IvfFile::open(IByteSource& source) {
  samples_.clear();
  duration_us_ = 0;
  width_ = height_ = 0;

  uint8_t header[kHeaderBytes];
  if (source.size() < kHeaderBytes || !read_exact(source, 0, ByteView(header))) return false;
  if (!tag_is(header, "DKIF")) return false;
  const uint32_t version = le16(header + 4);
  const uint32_t header_size = le16(header + 6);
  if (version > 1 || header_size < kHeaderBytes || header_size > source.size()) return false;
  if (tag_is(header + 8, "VP80")) codec_ = hardware::VideoCodec::Vp8;
  else if (tag_is(header + 8, "VP90")) codec_ = hardware::VideoCodec::Vp9;
  else if (tag_is(header + 8, "AV01")) codec_ = hardware::VideoCodec::Av1;
  else return false;
  width_ = le16(header + 12);
  height_ = le16(header + 14);
  const uint32_t denominator = le32(header + 16);
  const uint32_t numerator = le32(header + 20);
  if (width_ == 0 || height_ == 0 || denominator == 0 || numerator == 0) return false;

  CachedByteSource cache(source, allocator_, 65536);
  ByteBuffer probe(allocator_);
  bool have_av1_sequence = false, av1_reduced = false;
  uint64_t at = header_size;
  int64_t previous_us = 0, last_delta_us = 0;
  bool have_previous = false;

  while (at < source.size()) {
    if (samples_.count() >= kMaxSamples) break;
    if (source.size() - at < kFrameHeaderBytes) break;  // a frame header cut short
    uint8_t frame_header[kFrameHeaderBytes];
    if (cache.read(at, ByteView(frame_header)) != kFrameHeaderBytes) break;
    const uint64_t size = le32(frame_header);
    const uint64_t pts = le64(frame_header + 4);
    const uint64_t payload_at = at + kFrameHeaderBytes;
    if (size > source.size() - payload_at) break;  // the file ends inside the frame: keep the ones before it
    at = payload_at + size;

    int64_t pts_us;
    if (!timestamp_us(pts, denominator, numerator, &pts_us)) break;  // an unreasonable timestamp ends the usable part
    if (size == 0) continue;

    probe.clear();
    const uint64_t probe_size = size < kProbeBytes ? size : kProbeBytes;
    if (!probe.put_zeros(probe_size)) [[unlikely]] {
      samples_.clear();
      duration_us_ = 0;
      return false;
    }
    if (cache.read(payload_at, probe.writable_view()) != probe_size) break;
    bool keyframe = false;
    if (codec_ == hardware::VideoCodec::Vp8) keyframe = vp8_keyframe(probe.view());
    else if (codec_ == hardware::VideoCodec::Vp9) keyframe = vp9_keyframe(probe.view());
    else keyframe = av1_keyframe(probe.view(), &have_av1_sequence, &av1_reduced);

    if (have_previous && pts_us > previous_us) last_delta_us = pts_us - previous_us;
    previous_us = pts_us;
    have_previous = true;

    ContainerSample sample;
    sample.offset = payload_at;
    sample.size = static_cast<uint32_t>(size);
    sample.pts_us = pts_us;
    sample.dts_us = pts_us;
    sample.keyframe = keyframe;
    if (!samples_.push_back(sample)) [[unlikely]] return false;
  }
  if (samples_.empty()) return false;

  const int64_t tick_us = static_cast<int64_t>(static_cast<__int128>(numerator) * 1000000 / denominator);
  int64_t frame_us = last_delta_us > 0 ? last_delta_us : (tick_us >= 1000 ? tick_us : 33333);
  const int64_t last_pts = samples_[samples_.count() - 1].pts_us;
  duration_us_ = last_pts > INT64_MAX - frame_us ? INT64_MAX : last_pts + frame_us;
  return true;
}

bool IvfFile::read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const {
  if (index >= samples_.count()) return false;
  const ContainerSample& sample = samples_[index];
  if (sample.size == 0 || sample.offset > source.size() || sample.size > source.size() - sample.offset) return false;
  const uint64_t start = out->size();
  if (!out->put_zeros(sample.size)) [[unlikely]] return false;
  if (source.read(sample.offset, out->writable_view().subview(start, sample.size)) != sample.size) {
    out->truncate(start);
    return false;
  }
  return true;
}

}  // namespace media
