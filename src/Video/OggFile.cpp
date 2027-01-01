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

#include "Video/OggFile.hpp"

namespace media {

namespace {
constexpr uint64_t kMaxSamples = 1ull << 22;
constexpr uint64_t kMaxSpans = 1ull << 24;
constexpr uint64_t kMaxHeaderBytes = 16ull << 20;
constexpr uint64_t kMaxPacketBytes = 64ull << 20;

uint32_t le32(const uint8_t* p) { return p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
uint32_t be16(const uint8_t* p) { return (uint32_t{p[0]} << 8) | p[1]; }
uint32_t be24(const uint8_t* p) { return (uint32_t{p[0]} << 16) | (uint32_t{p[1]} << 8) | p[2]; }
uint32_t be32(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }
bool tag_is(const uint8_t* p, const char* t) {
  return p[0] == static_cast<uint8_t>(t[0]) && p[1] == static_cast<uint8_t>(t[1]) && p[2] == static_cast<uint8_t>(t[2]) && p[3] == static_cast<uint8_t>(t[3]);
}
}  // namespace

OggFile::OggFile(allocators::IAllocator& allocator)
    : VideoContainerFile(allocator), allocator_(allocator), config_(allocator), packets_(allocator), spans_(allocator), pending_(allocator), scratch_(allocator) {}

bool OggFile::open(IByteSource& source) {
  config_.clear();
  packets_.clear();
  spans_.clear();
  pending_.clear();
  scratch_.clear();
  pending_size_ = last_frame_ = 0;
  have_frame_ = false;
  version_major_ = version_minor_ = version_subminor_ = 0;
  width_ = height_ = fps_num_ = fps_den_ = keyframe_shift_ = 0;
  serial_ = 0;
  selected_ = in_packet_ = false;
  headers_ = 0;
  duration_us_ = 0;

  const uint64_t size = source.size();
  if (size < 27) return false;
  uint8_t page_header[27];
  if (!read_exact(source, 0, ByteView(page_header))) return false;
  if (!tag_is(page_header, "OggS") || page_header[4] != 0) return false;

  uint64_t at = 0;
  while (at + 27 <= size) {
    if (!read_exact(source, at, ByteView(page_header))) break;
    if (!tag_is(page_header, "OggS")) break;
    if (page_header[4] != 0) break;
    const uint8_t header_type = page_header[5];
    const uint32_t serial = le32(page_header + 14);
    const uint8_t segments = page_header[26];
    if (at + 27 + segments > size) break;
    uint8_t lacing[255];
    if (segments && !read_exact(source, at + 27, ByteView(lacing, segments))) break;
    uint64_t payload_size = 0;
    for (uint8_t i = 0; i < segments; ++i) payload_size += lacing[i];
    const uint64_t payload_at = at + 27 + segments;
    if (payload_at > size) break;
    const uint64_t available = size - payload_at < payload_size ? size - payload_at : payload_size;

    // A page that does not continue a packet starts a new one; an unfinished packet from before is dropped.
    if (!(header_type & 1)) {
      pending_.clear();
      pending_size_ = 0;
      in_packet_ = false;
    }
    const uint64_t packet_begin = packets_.count();
    const int64_t granule = static_cast<int64_t>(uint64_t{page_header[6]} | (uint64_t{page_header[7]} << 8) | (uint64_t{page_header[8]} << 16) |
                                                      (uint64_t{page_header[9]} << 24) | (uint64_t{page_header[10]} << 32) | (uint64_t{page_header[11]} << 40) |
                                                      (uint64_t{page_header[12]} << 48) | (uint64_t{page_header[13]} << 56));
    uint64_t cursor = 0;
    for (uint8_t i = 0; i < segments; ++i) {
      const uint32_t n = lacing[i];
      if (cursor > available || n > available - cursor) break;
      if (!in_packet_) {
        pending_.clear();
        pending_size_ = 0;
        in_packet_ = true;
      }
      if (n) {
        if (pending_size_ > kMaxPacketBytes - n) return false;
        if (spans_.count() + pending_.count() >= kMaxSpans) return false;
        Span span;
        span.offset = payload_at + cursor;
        span.size = n;
        if (!pending_.push_back(span)) return false;
        pending_size_ += n;
      }
      cursor += n;
      if (n < 255) {
        in_packet_ = false;
        if (!process_packet(source, serial)) return false;
      }
    }
    // The page's granule position says the frame number of its last complete video packet. Theora omits unchanged
    // frames, so the frame numbers are not always consecutive from one packet to the next (one frame per page).
    if (selected_ && packets_.count() > packet_begin && granule >= 0) {
      const uint64_t mask = (uint64_t{1} << keyframe_shift_) - 1;
      const uint64_t high = static_cast<uint64_t>(granule) >> keyframe_shift_;
      const uint64_t low = static_cast<uint64_t>(granule) & mask;
      int64_t last = static_cast<int64_t>(high + low);
      if (version_major_ > 3 || (version_major_ == 3 && (version_minor_ > 2 || (version_minor_ == 2 && version_subminor_ >= 1)))) --last;
      if (last >= 0) {
        const uint64_t completed = packets_.count() - packet_begin;
        for (uint64_t j = 0; j < completed; ++j) {
          int64_t frame = last - static_cast<int64_t>(completed - 1 - j);
          if (frame < 0 || (have_frame_ && static_cast<uint64_t>(frame) <= last_frame_)) frame = have_frame_ ? static_cast<int64_t>(last_frame_ + 1) : 0;
          const __int128 pts = static_cast<__int128>(frame) * 1000000 * fps_den_ / fps_num_;
          packets_[packet_begin + j].sample.pts_us = packets_[packet_begin + j].sample.dts_us = pts > INT64_MAX ? INT64_MAX : static_cast<int64_t>(pts);
          packets_[packet_begin + j].timed = true;
          last_frame_ = static_cast<uint64_t>(frame);
          have_frame_ = true;
        }
      }
    }
    // A page without a usable granule position leaves its frames in sequence after the last numbered one.
    for (uint64_t i = packet_begin; i < packets_.count(); ++i) {
      if (packets_[i].timed) continue;
      const uint64_t frame = have_frame_ ? last_frame_ + 1 : 0;
      const __int128 pts = static_cast<__int128>(frame) * 1000000 * fps_den_ / fps_num_;
      packets_[i].sample.pts_us = packets_[i].sample.dts_us = pts > INT64_MAX ? INT64_MAX : static_cast<int64_t>(pts);
      packets_[i].timed = true;
      last_frame_ = frame;
      have_frame_ = true;
    }
    // If the last segment ended the page with 255, the packet continues on the next page.
    at = payload_at + payload_size;
    if (payload_size > size - payload_at) break;  // truncated last page: its complete packets were kept
  }
  if (!selected_ || headers_ != 3 || width_ == 0 || height_ == 0 || fps_num_ == 0 || fps_den_ == 0) return false;
  // (A stream with no complete video frame is not a usable video file.)
  if (packets_.count() == 0) return false;
  if (packets_.count() > kMaxSamples) return false;
  const uint64_t end_frames = have_frame_ ? last_frame_ + 1 : packets_.count();
  __int128 duration = static_cast<__int128>(end_frames) * 1000000 * fps_den_ / fps_num_;
  duration_us_ = duration > INT64_MAX ? INT64_MAX : static_cast<int64_t>(duration);
  return true;
}

bool OggFile::select_theora(IByteSource& source) {
  uint8_t prefix[7];
  uint64_t got = 0;
  if (!read_prefix(source, 7, prefix, &got) || got < 7) return false;
  if (prefix[0] != 0x80 || !tag_is(prefix + 1, "theora")) return false;
  // (the whole identification packet is read below)
  scratch_.clear();
  if (!read_pending(source, kMaxHeaderBytes, &scratch_)) return false;
  return parse_ident(scratch_.view());
}

bool OggFile::parse_ident(ConstByteView packet) {
  if (packet.size() < 42) return false;
  const uint8_t* p = packet.data();
  if (p[0] != 0x80 || !tag_is(p + 1, "theora")) return false;
  const uint8_t major = p[7], minor = p[8], subminor = p[9];
  if (major > 3 || (major == 3 && minor > 2)) return false;
  const uint32_t frame_w = be16(p + 10) << 4;
  const uint32_t frame_h = be16(p + 12) << 4;
  const uint32_t pic_w = be24(p + 14);
  const uint32_t pic_h = be24(p + 17);
  const uint32_t pic_x = p[20], pic_y = p[21];
  const uint32_t fps_num = be32(p + 22), fps_den = be32(p + 26);
  if (frame_w == 0 || frame_h == 0 || pic_w == 0 || pic_h == 0 || pic_x > frame_w || pic_y > frame_h || pic_w > frame_w - pic_x || pic_h > frame_h - pic_y)
    return false;
  if (fps_num == 0 || fps_den == 0) return false;
  if (pic_w > hardware::VideoFormat::kMaxDimension || pic_h > hardware::VideoFormat::kMaxDimension) return false;
  const uint32_t shift = ((p[40] & 3u) << 3) | (p[41] >> 5);
  if (shift > 31 || ((p[41] >> 3) & 3u) == 3) return false;
  version_major_ = major;
  version_minor_ = minor;
  version_subminor_ = subminor;
  width_ = pic_w;
  height_ = pic_h;
  fps_num_ = fps_num;
  fps_den_ = fps_den;
  keyframe_shift_ = shift;
  return true;
}

bool OggFile::append_header(ByteBuffer* header, uint64_t size) {
  if (size > kMaxHeaderBytes || scratch_.size() > kMaxHeaderBytes - size) return false;
  const uint32_t n = static_cast<uint32_t>(scratch_.size());
  if (!header->put32(n)) return false;
  return header->append(scratch_.view());
}

bool OggFile::process_packet(IByteSource& source, uint32_t serial) {
  if (!selected_) {
    if (!select_theora(source)) return true;  // (not a Theora stream: keep looking)
    selected_ = true;
    serial_ = serial;
    // The identification packet is the first header packet.
    config_.clear();
    if (!append_header(&config_, scratch_.size())) return false;
    headers_ = 1;
    return true;
  }
  if (serial != serial_) return true;
  if (pending_size_ > kMaxPacketBytes) return false;

  // Header packets start with 0x80 (identification), 0x81 (comment) or 0x82 (setup).
  uint8_t first = 0;
  if (pending_size_ > 0) {
    uint64_t got = 0;
    if (!read_prefix(source, 1, &first, &got) || got == 0) return false;
  }
  if (pending_size_ > 0 && (first & 0x80)) {
    if (headers_ >= 3) return true;  // repeated headers are not part of the configuration
    scratch_.clear();
    if (!read_pending(source, kMaxHeaderBytes, &scratch_)) return false;
    if (!append_header(&config_, scratch_.size())) return false;
    ++headers_;
    return true;
  }

  // A video frame packet.
  if (packets_.count() >= kMaxSamples) return false;
  if (pending_size_ > 0xFFFFFFFFull) return false;
  if (spans_.count() + pending_.count() > kMaxSpans) return false;
  PacketMeta meta;
  const uint32_t first_span = static_cast<uint32_t>(spans_.count());
  for (uint64_t i = 0; i < pending_.count(); ++i)
    if (!spans_.push_back(pending_[i])) return false;
  meta.span_first = first_span;
  meta.span_count = static_cast<uint32_t>(pending_.count());
  meta.sample.size = static_cast<uint32_t>(pending_size_);
  if (pending_.count() && pending_[0].size) {
    uint8_t b = 0;
    if (!read_prefix(source, 1, &b, nullptr)) return false;
    meta.sample.keyframe = (b & 0x40) == 0;  // first bit 0 = data, second bit 0 = intra frame
  }
  if (!packets_.push_back(meta)) return false;
  return true;
}

bool OggFile::read_pending(IByteSource& source, uint64_t max_bytes, ByteBuffer* out) const {
  if (pending_size_ > max_bytes) return false;
  out->clear();
  if (!out->append_unwritten(pending_size_)) return false;
  ByteView dest = out->writable_view();
  uint64_t at = 0;
  for (uint64_t i = 0; i < pending_.count(); ++i) {
    const Span& span = pending_[i];
    if (span.size > dest.size() - at) {
      out->clear();
      return false;
    }
    if (span.size && !read_exact(source, span.offset, dest.subview(at, span.size))) {
      out->clear();
      return false;
    }
    at += span.size;
  }
  return at == dest.size();
}

bool OggFile::read_prefix(IByteSource& source, uint64_t max_bytes, uint8_t* out, uint64_t* got) const {
  uint64_t total = 0;
  for (uint64_t i = 0; i < pending_.count() && total < max_bytes; ++i) {
    const Span& span = pending_[i];
    if (span.size == 0) continue;
    uint64_t n = max_bytes - total;
    if (n > span.size) n = span.size;
    if (!read_exact(source, span.offset, ByteView(out + total, n))) return false;
    total += n;
  }
  if (got) *got = total;
  return true;
}

const ContainerSample& OggFile::video_sample(uint32_t index) const {
  static const ContainerSample none;
  return index < packets_.count() ? packets_[index].sample : none;
}

bool OggFile::read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const {
  if (!out || index >= packets_.count()) return false;
  const PacketMeta& meta = packets_[index];
  out->clear();
  if (!out->append_unwritten(meta.sample.size)) return false;
  ByteView dest = out->writable_view();
  uint64_t at = 0;
  for (uint32_t i = 0; i < meta.span_count; ++i) {
    const Span& span = spans_[meta.span_first + i];
    if (span.size > dest.size() - at || (span.size && !read_exact(source, span.offset, dest.subview(at, span.size)))) {
      out->clear();
      return false;
    }
    at += span.size;
  }
  if (at != dest.size()) {
    out->clear();
    return false;
  }
  return true;
}

}  // namespace media
