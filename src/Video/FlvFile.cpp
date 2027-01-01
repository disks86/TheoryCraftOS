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

#include "Video/FlvFile.hpp"

namespace media {

namespace {

constexpr uint64_t kMaxSamplesPerTrack = 1ull << 22;
constexpr uint32_t kMaxConfigBytes = 1u << 20;
constexpr uint32_t kMaxMetadataBytes = 4u << 20;

uint32_t be16(ConstByteView d, uint64_t at) { return (uint32_t{d[at]} << 8) | d[at + 1]; }
uint32_t be24(ConstByteView d, uint64_t at) { return (uint32_t{d[at]} << 16) | (uint32_t{d[at + 1]} << 8) | d[at + 2]; }
uint32_t be32(ConstByteView d, uint64_t at) {
  return (uint32_t{d[at]} << 24) | (uint32_t{d[at + 1]} << 16) | (uint32_t{d[at + 2]} << 8) | d[at + 3];
}

bool fourcc_is(uint32_t v, const char* tag) {
  return v == ((uint32_t{static_cast<uint8_t>(tag[0])} << 24) | (uint32_t{static_cast<uint8_t>(tag[1])} << 16) |
               (uint32_t{static_cast<uint8_t>(tag[2])} << 8) | uint32_t{static_cast<uint8_t>(tag[3])});
}

int32_t si24(uint32_t v) {
  const uint32_t x = v & 0xFFFFFFu;
  return (x & 0x800000u) ? static_cast<int32_t>(x | 0xFF000000u) : static_cast<int32_t>(x);
}

// Reads bits from a byte range; reading past the end sets a flag and gives zeros.
class Bits {
 public:
  explicit Bits(ConstByteView data) : data_(data) {}
  bool bit(uint32_t* out) {
    const uint64_t byte = pos_ >> 3;
    if (byte >= data_.size()) {
      overrun_ = true;
      *out = 0;
      return false;
    }
    *out = (data_[byte] >> (7 - (pos_ & 7))) & 1;
    ++pos_;
    return true;
  }
  bool u(uint32_t n, uint32_t* out) {
    if (n > 32) return false;
    uint32_t v = 0;
    for (uint32_t i = 0; i < n; ++i) {
      uint32_t b = 0;
      if (!bit(&b)) return false;
      v = (v << 1) | b;
    }
    *out = v;
    return true;
  }
  bool ue(uint32_t* out) {
    uint32_t zeros = 0;
    for (;;) {
      uint32_t b = 0;
      if (!bit(&b)) return false;
      if (b) break;
      if (++zeros > 31) return false;
    }
    uint32_t rest = 0;
    if (zeros && !u(zeros, &rest)) return false;
    *out = ((uint32_t{1} << zeros) - 1) + rest;
    return true;
  }
  bool skip(uint64_t n) {
    for (uint64_t i = 0; i < n; ++i) {
      uint32_t b = 0;
      if (!bit(&b)) return false;
    }
    return true;
  }
  bool ok() const { return !overrun_; }

 private:
  ConstByteView data_;
  uint64_t pos_ = 0;
  bool overrun_ = false;
};

// AMF0 metadata: only the top-level numeric properties onMetaData carries are read.
class AmfReader {
 public:
  explicit AmfReader(ConstByteView data) : data_(data) {}

  bool read_metadata(uint32_t* width, uint32_t* height, int64_t* duration_us, uint32_t* frame_duration_us) {
    uint8_t marker = 0;
    if (!marker_is(&marker) || marker != 2) return false;
    ConstByteView name;
    if (!string(&name) || name.size() != 10) return false;
    static const char kName[] = "onMetaData";
    for (uint64_t i = 0; i < 10; ++i)
      if (name[i] != static_cast<uint8_t>(kName[i])) return false;
    if (!marker_is(&marker)) return false;
    if (marker == 8) {
      if (!skip(4)) return false;
    } else if (marker != 3) {
      return false;
    }
    for (;;) {
      ConstByteView key;
      if (!string(&key)) return false;
      if (key.empty()) {
        uint8_t end = 0;
        return marker_is(&end) && end == 9;
      }
      if (!marker_is(&marker)) return false;
      if (marker == 0) {
        double value = 0;
        if (!number(&value)) return false;
        if (key_is(key, "width") && value > 0 && value < 1000000) *width = static_cast<uint32_t>(value + 0.5);
        else if (key_is(key, "height") && value > 0 && value < 1000000) *height = static_cast<uint32_t>(value + 0.5);
        else if (key_is(key, "duration") && value > 0 && value < 1e9) *duration_us = static_cast<int64_t>(value * 1000000.0 + 0.5);
        else if (key_is(key, "framerate") && value > 0 && value < 10000) *frame_duration_us = static_cast<uint32_t>(1000000.0 / value + 0.5);
      } else {
        if (!skip_value(marker, 0)) return false;
      }
      if (at_ > data_.size()) return false;
    }
  }

 private:
  static bool key_is(ConstByteView key, const char* text) {
    uint64_t n = 0;
    while (text[n]) ++n;
    if (key.size() != n) return false;
    for (uint64_t i = 0; i < n; ++i)
      if (key[i] != static_cast<uint8_t>(text[i])) return false;
    return true;
  }
  bool need(uint64_t n) { return n <= data_.size() - at_; }
  bool skip(uint64_t n) {
    if (!need(n)) return false;
    at_ += n;
    return true;
  }
  bool marker_is(uint8_t* out) {
    if (!need(1)) return false;
    *out = data_[at_++];
    return true;
  }
  bool number(double* out) {
    if (!need(8)) return false;
    const uint64_t bits = (uint64_t{be32(data_, at_)} << 32) | be32(data_, at_ + 4);
    at_ += 8;
    if (((bits >> 52) & 0x7FF) == 0x7FF) return false;
    *out = __builtin_bit_cast(double, bits);
    return true;
  }
  bool string(ConstByteView* out) {
    if (!need(2)) return false;
    const uint64_t len = be16(data_, at_);
    at_ += 2;
    if (!need(len)) return false;
    *out = data_.subview(at_, len);
    at_ += len;
    return true;
  }
  bool skip_object_body(uint32_t depth) {
    if (depth > 16) return false;
    for (;;) {
      ConstByteView key;
      if (!string(&key)) return false;
      if (key.empty()) {
        uint8_t end = 0;
        return marker_is(&end) && end == 9;
      }
      uint8_t marker = 0;
      if (!marker_is(&marker) || !skip_value(marker, depth)) return false;
    }
  }
  bool skip_value(uint8_t marker, uint32_t depth) {
    if (depth > 16) return false;
    switch (marker) {
      case 0: return skip(8);
      case 1: return skip(1);
      case 2: {
        ConstByteView s;
        return string(&s);
      }
      case 3: return skip_object_body(depth + 1);
      case 5:
      case 6: return true;
      case 8:
        if (!skip(4)) return false;
        return skip_object_body(depth + 1);
      case 10: {
        if (!need(4)) return false;
        const uint32_t count = be32(data_, at_);
        at_ += 4;
        if (count > 1000000) return false;
        for (uint32_t i = 0; i < count; ++i) {
          uint8_t m = 0;
          if (!marker_is(&m) || !skip_value(m, depth + 1)) return false;
        }
        return true;
      }
      case 11: return skip(10);
      case 12: {
        if (!need(4)) return false;
        const uint32_t len = be32(data_, at_);
        at_ += 4;
        return skip(len);
      }
      default: return false;
    }
  }

  ConstByteView data_;
  uint64_t at_ = 0;
};

bool parse_sps(ConstByteView nal, allocators::IAllocator& allocator, uint32_t* width, uint32_t* height) {
  if (nal.size() < 4) return false;
  ByteBuffer rbsp(allocator);
  for (uint64_t i = 1; i < nal.size(); ++i) {
    if (i + 2 < nal.size() && nal[i] == 0 && nal[i + 1] == 0 && nal[i + 2] == 3) {
      if (!rbsp.put8(0) || !rbsp.put8(0)) return false;
      i += 2;
    } else {
      if (!rbsp.put8(nal[i])) return false;
    }
  }
  Bits b(rbsp.view());
  uint32_t profile = 0, id = 0;
  if (!b.u(8, &profile) || !b.skip(8) || !b.skip(8) || !b.ue(&id)) return false;
  uint32_t chroma_format_idc = 1;
  if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 || profile == 118 ||
      profile == 128 || profile == 138 || profile == 139 || profile == 134 || profile == 135) {
    if (!b.ue(&chroma_format_idc) || chroma_format_idc > 3) return false;
    if (chroma_format_idc == 3) {
      uint32_t separate = 0;
      if (!b.bit(&separate)) return false;
    }
    uint32_t depth = 0;
    if (!b.ue(&depth) || !b.ue(&depth)) return false;
    uint32_t a = 0, scale_matrix = 0;
    if (!b.bit(&a) || !b.bit(&scale_matrix)) return false;
    if (scale_matrix) {
      const uint32_t lists = chroma_format_idc != 3 ? 8 : 12;
      for (uint32_t i = 0; i < lists; ++i) {
        uint32_t present = 0;
        if (!b.bit(&present)) return false;
        if (!present) continue;
        const uint32_t count = i < 6 ? 16 : 64;
        uint32_t last = 8, next = 8;
        for (uint32_t j = 0; j < count; ++j) {
          if (next != 0) {
            uint32_t delta = 0;
            if (!b.ue(&delta)) return false;
            next = (last + delta + 256) % 256;
          }
          last = next == 0 ? last : next;
        }
      }
    }
  }
  uint32_t v = 0;
  if (!b.ue(&v)) return false;   // log2_max_frame_num_minus4
  uint32_t poc = 0;
  if (!b.ue(&poc)) return false;
  if (poc == 0) {
    if (!b.ue(&v)) return false;
  } else if (poc == 1) {
    if (!b.bit(&v) || !b.ue(&v) || !b.ue(&v)) return false;
    uint32_t cycle = 0;
    if (!b.ue(&cycle)) return false;
    for (uint32_t i = 0; i < cycle; ++i)
      if (!b.ue(&v)) return false;
  } else if (poc != 2) {
    return false;
  }
  if (!b.ue(&v) || !b.bit(&v)) return false;   // max_num_ref_frames, gaps
  uint32_t width_mbs = 0, height_units = 0;
  if (!b.ue(&width_mbs) || !b.ue(&height_units)) return false;
  uint32_t frame_mbs_only = 0;
  if (!b.bit(&frame_mbs_only)) return false;
  if (!frame_mbs_only) {
    uint32_t adaptive = 0;
    if (!b.bit(&adaptive)) return false;
  }
  uint32_t direct = 0, crop = 0;
  if (!b.bit(&direct) || !b.bit(&crop)) return false;
  uint32_t left = 0, right = 0, top = 0, bottom = 0;
  if (crop) {
    if (!b.ue(&left) || !b.ue(&right) || !b.ue(&top) || !b.ue(&bottom)) return false;
  }
  if (!b.ok() || width_mbs > 4096 || height_units > 4096) return false;
  const uint32_t sub_width = chroma_format_idc == 3 || chroma_format_idc == 0 ? 1 : 2;
  const uint32_t sub_height = chroma_format_idc == 1 ? 2 : 1;
  const uint64_t w = (uint64_t{width_mbs} + 1) * 16;
  const uint64_t frame_h = (uint64_t{height_units} + 1) * 16 * (2 - frame_mbs_only);
  const uint64_t crop_x = (uint64_t{left} + right) * sub_width;
  const uint64_t crop_y = (uint64_t{top} + bottom) * sub_height * (2 - frame_mbs_only);
  if (crop_x >= w || crop_y >= frame_h) return false;
  const uint64_t final_w = w - crop_x, final_h = frame_h - crop_y;
  if (final_w > 65535 || final_h > 65535) return false;
  *width = static_cast<uint32_t>(final_w);
  *height = static_cast<uint32_t>(final_h);
  return *width > 0 && *height > 0;
}

bool parse_avc_config(ConstByteView cfg, allocators::IAllocator& allocator, uint32_t* width, uint32_t* height) {
  if (cfg.size() < 7) return false;
  const uint32_t length_size = (cfg[4] & 3) + 1;
  if (length_size < 1 || length_size > 4) return false;
  uint32_t count = cfg[5] & 0x1F;
  if (count > 32) return false;
  uint64_t at = 6;
  for (uint32_t i = 0; i < count; ++i) {
    if (cfg.size() - at < 2) return false;
    const uint32_t len = be16(cfg, at);
    at += 2;
    if (len == 0 || cfg.size() - at < len) return false;
    if (parse_sps(cfg.subview(at, len), allocator, width, height)) return true;
    at += len;
  }
  return false;
}

bool parse_aac_config(ConstByteView cfg, uint32_t* rate, uint8_t* channels) {
  Bits b(cfg);
  uint32_t object_type = 0;
  if (!b.u(5, &object_type)) return false;
  if (object_type == 31) {
    uint32_t ext = 0;
    if (!b.u(6, &ext)) return false;
  }
  uint32_t freq_index = 0;
  if (!b.u(4, &freq_index)) return false;
  static const uint32_t kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
  uint32_t sample_rate = 0;
  if (freq_index == 15) {
    if (!b.u(24, &sample_rate)) return false;
  } else if (freq_index < 13) {
    sample_rate = kRates[freq_index];
  } else {
    return false;
  }
  uint32_t channel_config = 0;
  if (!b.u(4, &channel_config)) return false;
  if (sample_rate == 0) return false;
  static const uint8_t kChannels[] = {0, 1, 2, 3, 4, 5, 6, 8};
  *rate = sample_rate;
  *channels = channel_config < 8 ? kChannels[channel_config] : 0;
  return true;
}

bool parse_mp3_header(ConstByteView data, uint32_t* rate, uint8_t* channels) {
  uint64_t at = 0;
  // Skip an ID3v2 tag if the first audio tag starts with one.
  if (data.size() >= 10 && data[0] == 'I' && data[1] == 'D' && data[2] == '3') {
    const uint32_t size = (uint32_t{static_cast<uint8_t>(data[6] & 0x7F)} << 21) | (uint32_t{static_cast<uint8_t>(data[7] & 0x7F)} << 14) |
                          (uint32_t{static_cast<uint8_t>(data[8] & 0x7F)} << 7) | static_cast<uint8_t>(data[9] & 0x7F);
    at = 10 + size;
  }
  for (uint64_t i = at; i + 4 <= data.size() && i < at + 4096; ++i) {
    if (data[i] != 0xFF || (data[i + 1] & 0xE0) != 0xE0) continue;
    const uint32_t version = (data[i + 1] >> 3) & 3;
    const uint32_t layer = (data[i + 1] >> 1) & 3;
    if (version == 1 || layer == 0) continue;
    const uint32_t sr_index = (data[i + 2] >> 2) & 3;
    if (sr_index == 3) continue;
    static const uint32_t kBaseRates[] = {44100, 48000, 32000};
    uint32_t sample_rate = kBaseRates[sr_index];
    if (version == 2) sample_rate /= 2;
    else if (version == 0) sample_rate /= 4;
    *rate = sample_rate;
    *channels = ((data[i + 3] >> 6) & 3) == 3 ? 1 : 2;
    return true;
  }
  return false;
}

bool read_part(IByteSource& source, uint64_t offset, uint64_t count, ByteView out) {
  if (count > out.size()) return false;
  return source.read(offset, out.first(count)) == count;
}

}  // namespace

void FlvFile::clear() {
  video_samples.clear();
  video_config_.clear();
  audio_.reset();
  width_ = height_ = 0;
  duration_us_ = 0;
  metadata_width_ = metadata_height_ = 0;
  metadata_duration_us_ = 0;
  frame_duration_us_ = 0;
  codec_ = hardware::VideoCodec::H264;
}

bool FlvFile::open(IByteSource& source) {
  clear();
  if (source.size() < 13) return false;
  uint8_t header[13];
  if (source.read(0, ByteView(header)) != 13) return false;
  if (header[0] != 'F' || header[1] != 'L' || header[2] != 'V' || header[3] != 1) return false;
  if ((header[4] & 0xFA) != 0) return false;   // reserved bits must be zero
  const uint32_t data_offset = be32(ConstByteView(header), 5);
  if (data_offset < 9 || data_offset > source.size()) return false;
  if (source.size() - data_offset < 4) return false;

  bool have_video_codec = false;
  hardware::VideoCodec video_codec = hardware::VideoCodec::H264;
  uint32_t sps_width = 0, sps_height = 0;
  ByteBuffer metadata(allocator_);
  CachedByteSource cached(source, allocator_);
  uint64_t at = uint64_t{data_offset} + 4;
  uint32_t last_raw_ts = 0;
  uint64_t wrap_us = 0;
  bool have_ts = false;
  uint32_t last_video_dts_us = 0;

  while (at + 11 <= source.size()) {
    uint8_t th[11];
    if (cached.read(at, ByteView(th)) != 11) break;
    const uint8_t tag_type = th[0];
    const uint32_t data_size = be24(ConstByteView(th), 1);
    const uint32_t raw_ts = be24(ConstByteView(th), 4) | (uint32_t{th[7]} << 24);
    const uint64_t body_at = at + 11;
    if (body_at > source.size() || data_size > source.size() - body_at) break;   // cut short: keep whole tags read so far
    const uint64_t next = body_at + data_size;
    if (have_ts && raw_ts < last_raw_ts && last_raw_ts - raw_ts > 0x80000000u) wrap_us += (uint64_t{1} << 32) * 1000;   // (milliseconds wrap)
    if (!have_ts || raw_ts >= last_raw_ts || last_raw_ts - raw_ts > 0x80000000u) last_raw_ts = raw_ts;
    have_ts = true;
    const int64_t dts_us = static_cast<int64_t>((uint64_t{raw_ts} * 1000) + wrap_us);
    if (dts_us < 0) break;

    if (tag_type == 18) {   // script data (onMetaData)
      if (data_size > 0 && data_size <= kMaxMetadataBytes) {
        metadata.clear();
        if (!metadata.append_filled(data_size, [&](ByteView v) { return read_part(cached, body_at, data_size, v); })) {
          clear();
          return false;
        }
        AmfReader amf(metadata.view());
        uint32_t w = 0, h = 0, fd = 0;
        int64_t dur = 0;
        if (amf.read_metadata(&w, &h, &dur, &fd)) {
          if (w) metadata_width_ = w;
          if (h) metadata_height_ = h;
          if (dur > metadata_duration_us_) metadata_duration_us_ = dur;
          if (fd) frame_duration_us_ = fd;
        }
      }
    } else if (tag_type == 8 && data_size >= 2) {   // audio
      uint8_t ah[16];
      const uint64_t got = data_size < sizeof(ah) ? data_size : sizeof(ah);
      if (cached.read(body_at, ByteView(ah, got)) != got) break;
      const uint8_t flags = ah[0];
      const uint8_t format = flags >> 4;
      const uint32_t sample_rate_flag = 44100u << ((flags & 0x0C) >> 2) >> 3;
      const uint8_t channels_flag = (flags & 0x01) ? 2 : 1;
      if (format == 10) {   // AAC
        if (got >= 2) {
          const uint8_t packet_type = ah[1];
          if (packet_type == 0) {   // AudioSpecificConfig
            const uint32_t cfg_size = data_size - 2;
            if (cfg_size > 0 && cfg_size <= kMaxConfigBytes) {
              if (!audio_) {
                audio_ = UniquePointer<ContainerAudioTrack>::make(allocator_, allocator_);
                if (!audio_) {
                  clear();
                  return false;
                }
              }
              if (audio_->codec == ContainerAudioCodec::Unknown) {
                uint8_t cfg_bytes[16];
                const uint64_t n = cfg_size < sizeof(cfg_bytes) ? cfg_size : sizeof(cfg_bytes);
                if (cached.read(body_at + 2, ByteView(cfg_bytes, n)) == n) {
                  uint32_t rate = 0;
                  uint8_t channels = 0;
                  if (parse_aac_config(ConstByteView(cfg_bytes, n), &rate, &channels) && rate >= 4000 && rate <= 192000) {
                    audio_->codec = ContainerAudioCodec::Aac;
                    audio_->sample_rate = rate;
                    audio_->channels = channels;
                  } else {
                    audio_->codec = ContainerAudioCodec::Aac;
                    audio_->sample_rate = sample_rate_flag;
                    audio_->channels = channels_flag;
                  }
                }
                audio_->config.clear();
                if (!audio_->config.append_filled(cfg_size, [&](ByteView v) { return read_part(cached, body_at + 2, cfg_size, v); })) {
                  clear();
                  return false;
                }
              }
            }
          } else if (packet_type == 1 && audio_ && audio_->codec == ContainerAudioCodec::Aac) {
            const uint32_t payload_size = data_size - 2;
            if (payload_size > 0 && audio_->samples.count() < kMaxSamplesPerTrack) {
              ContainerSample s;
              s.offset = body_at + 2;
              s.size = payload_size;
              s.dts_us = dts_us;
              s.pts_us = dts_us;
              s.keyframe = true;
              if (!audio_->samples.push_back(s)) {
                clear();
                return false;
              }
            }
          }
        }
      } else if (format == 2 || format == 14) {   // MP3 / MPEG audio
        if (!audio_) {
          audio_ = UniquePointer<ContainerAudioTrack>::make(allocator_, allocator_);
          if (!audio_) {
            clear();
            return false;
          }
        }
        if (audio_->codec == ContainerAudioCodec::Unknown) {
          audio_->codec = ContainerAudioCodec::MpegAudio;
          audio_->sample_rate = format == 14 ? 8000 : sample_rate_flag;
          audio_->channels = channels_flag;
          if (got >= 5) {
            uint32_t rate = 0;
            uint8_t channels = 0;
            if (parse_mp3_header(ConstByteView(ah + 1, got - 1), &rate, &channels)) {
              audio_->sample_rate = rate;
              audio_->channels = channels;
            }
          }
        }
        if (audio_->codec == ContainerAudioCodec::MpegAudio) {
          const uint32_t payload_size = data_size - 1;
          if (payload_size > 0 && audio_->samples.count() < kMaxSamplesPerTrack) {
            ContainerSample s;
            s.offset = body_at + 1;
            s.size = payload_size;
            s.dts_us = dts_us;
            s.pts_us = dts_us;
            s.keyframe = true;
            if (!audio_->samples.push_back(s)) {
              clear();
              return false;
            }
          }
        }
      }
    } else if (tag_type == 9 && data_size >= 2) {   // video
      uint8_t head[24];
      const uint64_t got = data_size < sizeof(head) ? data_size : sizeof(head);
      if (cached.read(body_at, ByteView(head, got)) != got) break;
      const uint8_t flags = head[0];
      const bool enhanced = (flags & 0x80) != 0;
      uint32_t frame_type = 0;
      uint32_t packet_type = 0;
      uint32_t codec_id = 0;
      uint32_t fourcc = 0;
      uint64_t off = 1;
      if (enhanced) {
        frame_type = (flags >> 4) & 7;
        packet_type = flags & 0x0F;
        if (packet_type == 7 || packet_type == 6) {   // modifiers / multitrack: not handled
          at = next + 4;
          if (next > source.size() - 4) break;
          continue;
        }
        if (frame_type == 5) {   // video info/command
          at = next + 4;
          if (next > source.size() - 4) break;
          continue;
        }
        if (got < 5) {
          at = next + 4;
          if (next > source.size() - 4) break;
          continue;
        }
        fourcc = be32(ConstByteView(head), 1);
        off = 5;
        codec_id = 0xFF;   // enhanced: identified by the FourCC
      } else {
        frame_type = (flags >> 4) & 0x0F;
        codec_id = flags & 0x0F;
        if (frame_type == 5) {   // video info/command
          at = next + 4;
          if (next > source.size() - 4) break;
          continue;
        }
      }

      hardware::VideoCodec candidate = video_codec;
      bool is_supported = false;
      bool is_avc = false, is_hevc = false, is_vp9 = false, is_av1 = false, is_h263 = false;
      if (enhanced) {
        if (fourcc_is(fourcc, "avc1")) {
          candidate = hardware::VideoCodec::H264;
          is_avc = is_supported = true;
        } else if (fourcc_is(fourcc, "hvc1") || fourcc_is(fourcc, "hev1")) {
          candidate = hardware::VideoCodec::Hevc;
          is_hevc = is_supported = true;
        } else if (fourcc_is(fourcc, "vp09")) {
          candidate = hardware::VideoCodec::Vp9;
          is_vp9 = is_supported = true;
        } else if (fourcc_is(fourcc, "av01")) {
          candidate = hardware::VideoCodec::Av1;
          is_av1 = is_supported = true;
        }
      } else if (codec_id == 7) {
        candidate = hardware::VideoCodec::H264;
        is_avc = is_supported = true;
      } else if (codec_id == 12) {
        candidate = hardware::VideoCodec::Hevc;
        is_hevc = is_supported = true;
      } else if (codec_id == 8) {
        candidate = hardware::VideoCodec::H263;
        is_h263 = is_supported = true;
      }
      if (!is_supported) {
        at = next + 4;
        if (next > source.size() - 4) break;
        continue;
      }
      if (have_video_codec && candidate != video_codec) {
        at = next + 4;
        if (next > source.size() - 4) break;
        continue;
      }

      bool key = frame_type == 1 || frame_type == 4;
      uint64_t payload_off = off;
      bool have_payload = false;
      bool is_config = false;
      bool is_coded = false;
      int32_t cts_ms = 0;

      if (is_h263) {
        have_payload = got > off;
        payload_off = off;
        is_coded = have_payload;
      } else if (is_avc || is_hevc) {
        uint32_t ptype = 0;
        if (enhanced) {
          ptype = packet_type;
        } else {
          if (got < off + 1) {
            at = next + 4;
            if (next > source.size() - 4) break;
            continue;
          }
          ptype = head[off];
          off += 1;
        }
        if (!enhanced || ptype == 1) {
          if (got < off + 3) {
            at = next + 4;
            if (next > source.size() - 4) break;
            continue;
          }
          cts_ms = si24(be24(ConstByteView(head), off));
          off += 3;
        }
        if (ptype == 0) {
          is_config = true;
          payload_off = off;
        } else if (ptype == 1 || ptype == 3) {
          payload_off = off;
          is_coded = data_size > payload_off;
        }
      } else {   // VP9 / AV1
        if (packet_type == 0) {
          is_config = true;
          payload_off = off;
        } else if (packet_type == 1 || packet_type == 3) {
          payload_off = off;
          is_coded = data_size > payload_off;
        }
      }

      if (is_config) {
        if (have_video_codec) {
          at = next + 4;
          if (next > source.size() - 4) break;
          continue;
        }
        const uint32_t cfg_size = data_size > payload_off ? data_size - static_cast<uint32_t>(payload_off) : 0;
        if (cfg_size > 0 && cfg_size <= kMaxConfigBytes) {
          video_config_.clear();
          if (!video_config_.append_filled(cfg_size, [&](ByteView v) { return read_part(cached, body_at + payload_off, cfg_size, v); })) {
            clear();
            return false;
          }
          if (is_avc) parse_avc_config(video_config_.view(), allocator_, &sps_width, &sps_height);
          video_codec = candidate;
          have_video_codec = true;
        }
      } else if (is_coded && data_size > payload_off && video_samples.count() < kMaxSamplesPerTrack) {
        if (!have_video_codec) {
          // A stream without a configuration record: AVC/HEVC/VP9/AV1 can still be read if the decoder finds its headers in the packets.
          if (is_avc || is_hevc || is_vp9 || is_av1) {
            video_codec = candidate;
            have_video_codec = true;
          } else {
            at = next + 4;
            if (next > source.size() - 4) break;
            continue;
          }
        }
        if (!have_video_codec || candidate != video_codec) {
          at = next + 4;
          if (next > source.size() - 4) break;
          continue;
        }
        if (is_avc && !key && got > payload_off + 4) {
          // Also recognise an IDR picture when the frame type is not marked as a key frame.
          const uint32_t nal_len = be32(ConstByteView(head), payload_off);
          const uint8_t nal_type = head[payload_off + 4] & 0x1F;
          if (nal_len > 0 && nal_type == 5) key = true;
        }
        ContainerSample s;
        s.offset = body_at + payload_off;
        s.size = data_size - static_cast<uint32_t>(payload_off);
        s.dts_us = dts_us;
        s.pts_us = dts_us + int64_t{cts_ms} * 1000;
        if (s.pts_us < 0) s.pts_us = 0;
        s.keyframe = key;
        if (!video_samples.push_back(s)) {
          clear();
          return false;
        }
        last_video_dts_us = static_cast<uint32_t>(dts_us / 1000);
      }
    }
    if (next > source.size() - 4) break;   // no PreviousTagSize: the end is after this tag
    at = next + 4;
  }

  if (!have_video_codec || video_samples.count() == 0) {
    clear();
    return false;
  }
  codec_ = video_codec;
  width_ = metadata_width_ ? metadata_width_ : sps_width;
  height_ = metadata_height_ ? metadata_height_ : sps_height;

  // The end of each track: the last picture's time plus a frame, the last sound packet plus one AAC frame, or the metadata duration.
  int64_t video_end = 0;
  int64_t first_video_pts = video_samples[0].pts_us;
  int64_t last_video_pts = video_samples[0].pts_us;
  for (uint32_t i = 0; i < video_samples.count(); ++i) {
    if (video_samples[i].pts_us < first_video_pts) first_video_pts = video_samples[i].pts_us;
    if (video_samples[i].pts_us > last_video_pts) last_video_pts = video_samples[i].pts_us;
  }
  uint32_t frame_us = frame_duration_us_;
  if (frame_us == 0 && video_samples.count() >= 2) {
    const int64_t delta = static_cast<int64_t>(last_video_dts_us) * 1000 - video_samples[video_samples.count() - 2].dts_us;
    if (delta > 0 && delta < 10000000) frame_us = static_cast<uint32_t>(delta);
  }
  if (frame_us == 0) frame_us = 33333;
  video_end = last_video_pts + frame_us;
  if (first_video_pts < 0) video_end += -first_video_pts;
  int64_t audio_end = 0;
  if (audio_ && audio_->samples.count() > 0) {
    int64_t last_audio_pts = audio_->samples[0].pts_us;
    for (uint32_t i = 0; i < audio_->samples.count(); ++i)
      if (audio_->samples[i].pts_us > last_audio_pts) last_audio_pts = audio_->samples[i].pts_us;
    const uint32_t packet_us = audio_->codec == ContainerAudioCodec::Aac && audio_->sample_rate
                                   ? static_cast<uint32_t>((uint64_t{1024} * 1000000 + audio_->sample_rate / 2) / audio_->sample_rate)
                                   : 24000;
    audio_end = last_audio_pts + packet_us;
    audio_->duration_us = audio_end;
  }
  duration_us_ = video_end > audio_end ? video_end : audio_end;
  if (metadata_duration_us_ > duration_us_) duration_us_ = metadata_duration_us_;
  if (duration_us_ <= 0) duration_us_ = 1;
  return true;
}

bool FlvFile::read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const {
  out->clear();
  const ContainerSample* s = video_samples.get(index);
  if (!s || s->size == 0) return false;
  if (s->offset > source.size() || s->size > source.size() - s->offset) return false;
  return out->append_filled(s->size, [&](ByteView v) { return source.read(s->offset, v) == s->size; });
}

bool FlvFile::read_audio_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const {
  out->clear();
  if (!audio_) return false;
  const ContainerSample* s = audio_->samples.get(index);
  if (!s || s->size == 0) return false;
  if (s->offset > source.size() || s->size > source.size() - s->offset) return false;
  return out->append_filled(s->size, [&](ByteView v) { return source.read(s->offset, v) == s->size; });
}

}  // namespace media
