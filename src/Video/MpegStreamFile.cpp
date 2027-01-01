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

#include "Video/MpegStreamFile.hpp"

namespace media {

namespace {

constexpr uint64_t kMaxSampleBytes = 256ull << 20;
constexpr uint64_t kMaxScanBuffer = 4096;

using StreamChunk = MpegStreamFile::Chunk;

uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((uint32_t{p[0]} << 8) | p[1]); }

int64_t pts_to_us(uint64_t pts) { return static_cast<int64_t>((pts * 1000) / 90); }

// The 33-bit PTS/DTS in the five bytes at `p`.
uint64_t parse_pts33(const uint8_t* p) {
  return (uint64_t{static_cast<uint32_t>((p[0] >> 1) & 7)} << 30) | (uint64_t{static_cast<uint32_t>(p[1])} << 22) |
         (uint64_t{static_cast<uint32_t>((p[2] >> 1) & 0x7F)} << 15) | (uint64_t{static_cast<uint32_t>(p[3])} << 7) |
         static_cast<uint32_t>((p[4] >> 1) & 0x7F);
}

// A logical byte stream made of pieces of a source file (the PES payloads of one stream).
class LogicalSource {
 public:
  LogicalSource(IByteSource& source, const List<StreamChunk>& chunks, const List<uint64_t>& starts, uint64_t total)
      : source_(source), chunks_(chunks), starts_(starts), total_(total) {}

  uint64_t size() const { return total_; }

  bool read(uint64_t pos, ByteView out) const {
    uint64_t done = 0;
    while (done < out.size()) {
      if (pos >= total_) return false;
      const StreamChunk* chunk = find_chunk(pos);
      if (!chunk) return false;
      const uint64_t within = pos - starts_[chunk_index_];
      uint64_t n = chunk->size - within;
      if (n > out.size() - done) n = out.size() - done;
      if (source_.read(chunk->offset + within, out.subview(done, n)) != n) return false;
      done += n;
      pos += n;
    }
    return true;
  }

  bool read_small(uint64_t pos, uint8_t* out, uint64_t n) const {
    if (pos > total_ || n > total_ - pos) return false;
    return read(pos, ByteView(out, n));
  }

  // The next 00 00 01 start code in [from, limit); `found` is the 00, `code` the byte after 01.
  bool next_start_code(uint64_t from, uint64_t limit, uint64_t* found, uint8_t* code) const {
    if (from >= limit || limit > total_) return false;
    uint8_t window[kMaxScanBuffer + 3];
    uint64_t at = from, have = 0;
    while (at < limit) {
      uint64_t want = kMaxScanBuffer;
      if (want > limit - at) want = limit - at;
      if (want > sizeof(window) - have) want = sizeof(window) - have;
      if (want == 0) break;
      if (!read(at, ByteView(window + have, want))) return false;
      at += want;
      have += want;
      for (uint64_t i = 0; i + 3 < have; ++i) {
        if (window[i] == 0 && window[i + 1] == 0 && window[i + 2] == 1) {
          *found = at - have + i;
          *code = window[i + 3];
          return true;
        }
      }
      if (have < 3) break;
      const uint64_t keep = 3;
      for (uint64_t i = 0; i < keep; ++i) window[i] = window[have - keep + i];
      have = keep;
    }
    return false;
  }

 private:
  const StreamChunk* find_chunk(uint64_t pos) const {
    if (chunks_.count() == 0) return nullptr;
    uint64_t lo = 0, hi = chunks_.count() - 1;
    if (pos < starts_[lo]) return nullptr;
    while (lo < hi) {
      const uint64_t mid = (lo + hi + 1) / 2;
      if (starts_[mid] <= pos) lo = mid;
      else hi = mid - 1;
    }
    chunk_index_ = lo;
    if (pos >= starts_[lo] + chunks_[lo].size) return nullptr;
    return &chunks_[lo];
  }

  IByteSource& source_;
  const List<StreamChunk>& chunks_;
  const List<uint64_t>& starts_;
  uint64_t total_;
  mutable uint64_t chunk_index_ = 0;
};

// A four-byte start code (00 00 00 01) has its leading zero before the 00 00 01 the scanner finds.
uint64_t start_with_leading_zero(const LogicalSource& ls, uint64_t code_pos) {
  if (code_pos > 0 && code_pos <= 3) {
    uint8_t z[3] = {};
    if (ls.read_small(0, z, code_pos)) {
      bool all_zero = true;
      for (uint64_t i = 0; i < code_pos; ++i)
        if (z[i] != 0) all_zero = false;
      if (all_zero) return 0;
    }
  }
  return code_pos;
}

// Exp-Golomb reader over a short RBSP.
class BitReader {
 public:
  BitReader(const uint8_t* data, uint64_t size) : data_(data), bits_(size * 8) {}
  bool bit(uint32_t* out) {
    if (bit_ >= bits_) return false;
    *out = (data_[bit_ / 8] >> (7 - bit_ % 8)) & 1;
    ++bit_;
    return true;
  }
  bool bits(int count, uint32_t* out) {
    uint32_t v = 0, b = 0;
    for (int i = 0; i < count; ++i) {
      if (!bit(&b)) return false;
      v = (v << 1) | b;
    }
    *out = v;
    return true;
  }
  bool ue(uint32_t* out) {
    uint32_t zeros = 0;
    uint32_t b = 0;
    while (true) {
      if (!bit(&b)) return false;
      if (b) break;
      if (++zeros > 31) return false;
    }
    uint64_t value = 1;
    for (uint32_t i = 0; i < zeros; ++i) {
      if (!bit(&b)) return false;
      value = (value << 1) | b;
      if (value > 0xFFFFFFFFull) return false;
    }
    *out = static_cast<uint32_t>(value - 1);
    return true;
  }
  bool se(int32_t* out) {
    uint32_t k = 0;
    if (!ue(&k)) return false;
    *out = (k & 1) ? static_cast<int32_t>((k + 1) / 2) : -static_cast<int32_t>(k / 2);
    return true;
  }

 private:
  const uint8_t* data_;
  uint64_t bits_;
  uint64_t bit_ = 0;
};

bool read_rbsp_prefix(const LogicalSource& ls, uint64_t pos, uint64_t total, uint8_t* out, uint64_t cap, uint64_t* out_len) {
  uint8_t raw[64];
  if (cap > sizeof(raw)) cap = sizeof(raw);
  if (pos > total) return false;
  uint64_t n = total - pos < cap ? total - pos : cap;
  if (!ls.read_small(pos, raw, n)) return false;
  uint64_t m = 0;
  for (uint64_t i = 0; i < n; ++i) {
    if (raw[i] == 3 && m >= 2 && out[m - 1] == 0 && out[m - 2] == 0) continue;
    out[m++] = raw[i];
  }
  *out_len = m;
  return true;
}

bool h264_first_mb(const LogicalSource& ls, uint64_t pos, uint64_t total, uint32_t* first_mb) {
  uint8_t rbsp[32];
  uint64_t n = 0;
  if (!read_rbsp_prefix(ls, pos, total, rbsp, sizeof(rbsp), &n) || n == 0) return false;
  BitReader br(rbsp, n);
  return br.ue(first_mb);
}

bool skip_scaling_list(BitReader& br, uint32_t size) {
  int32_t last = 8, next = 8;
  for (uint32_t j = 0; j < size; ++j) {
    if (next != 0) {
      int32_t delta = 0;
      if (!br.se(&delta)) return false;
      next = (last + delta + 256) % 256;
    }
    last = next == 0 ? last : next;
  }
  return true;
}

bool parse_h264_sps(const LogicalSource& ls, uint64_t payload, uint64_t total, uint32_t* out_width, uint32_t* out_height, int64_t* out_frame_us) {
  uint8_t rbsp[256];
  uint64_t n = 0;
  if (!read_rbsp_prefix(ls, payload, total, rbsp, sizeof(rbsp), &n) || n < 4) return false;
  BitReader br(rbsp, n);
  uint32_t profile = 0, constraints = 0, level = 0, sps_id = 0;
  uint32_t b = 0;
  for (int i = 0; i < 8; ++i) {
    if (!br.bit(&b)) return false;
    profile = (profile << 1) | b;
  }
  for (int i = 0; i < 8; ++i) {
    if (!br.bit(&b)) return false;
    constraints = (constraints << 1) | b;
  }
  for (int i = 0; i < 8; ++i) {
    if (!br.bit(&b)) return false;
    level = (level << 1) | b;
  }
  (void)constraints;
  (void)level;
  if (!br.ue(&sps_id)) return false;
  uint32_t chroma_format_idc = 1;
  bool separate = false;
  if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 || profile == 118 ||
      profile == 128 || profile == 138 || profile == 139 || profile == 134 || profile == 135) {
    if (!br.ue(&chroma_format_idc) || chroma_format_idc > 3) return false;
    if (chroma_format_idc == 3) {
      if (!br.bit(&b)) return false;
      separate = b != 0;
    }
    uint32_t v = 0;
    if (!br.ue(&v) || !br.ue(&v)) return false;
    if (!br.bit(&b)) return false;
    if (b) {
      if (!br.ue(&v)) return false;
      if (v > 12) return false;
      const uint32_t lists = chroma_format_idc != 3 ? 8u : 12u;
      for (uint32_t i = 0; i < lists; ++i) {
        if (!br.bit(&b)) return false;
        if (b && !skip_scaling_list(br, i < 6 ? 16 : 64)) return false;
      }
    }
  }
  (void)separate;
  uint32_t log2_max_frame_num_minus4 = 0, pic_order_cnt_type = 0;
  if (!br.ue(&log2_max_frame_num_minus4)) return false;
  if (!br.ue(&pic_order_cnt_type) || pic_order_cnt_type > 2) return false;
  if (pic_order_cnt_type == 0) {
    uint32_t v = 0;
    if (!br.ue(&v)) return false;
  } else if (pic_order_cnt_type == 1) {
    if (!br.bit(&b)) return false;
    int32_t se = 0;
    if (!br.se(&se) || !br.se(&se)) return false;
    uint32_t cycle = 0;
    if (!br.ue(&cycle) || cycle > 256) return false;
    for (uint32_t i = 0; i < cycle; ++i)
      if (!br.se(&se)) return false;
  }
  uint32_t max_num_ref_frames = 0, pic_width_mbs = 0, pic_height_map = 0;
  if (!br.ue(&max_num_ref_frames) || !br.bit(&b) || !br.ue(&pic_width_mbs) || !br.ue(&pic_height_map) || pic_width_mbs >= 4096 || pic_height_map >= 4096)
    return false;
  uint32_t frame_mbs_only = 0;
  if (!br.bit(&frame_mbs_only)) return false;
  if (!frame_mbs_only && !br.bit(&b)) return false;
  if (!br.bit(&b)) return false;
  uint32_t crop_left = 0, crop_right = 0, crop_top = 0, crop_bottom = 0;
  if (!br.bit(&b)) return false;
  if (b) {
    if (!br.ue(&crop_left) || !br.ue(&crop_right) || !br.ue(&crop_top) || !br.ue(&crop_bottom)) return false;
  }
  const uint32_t sub_width = chroma_format_idc == 3 ? 1u : 2u;
  const uint32_t sub_height = chroma_format_idc == 1 ? 2u : 1u;
  const uint32_t crop_unit_x = chroma_format_idc == 0 ? 1u : sub_width;
  const uint32_t crop_unit_y = (chroma_format_idc == 0 ? 1u : sub_height) * (2u - frame_mbs_only);
  const uint64_t w = uint64_t{pic_width_mbs + 1} * 16;
  const uint64_t h = uint64_t{2 - frame_mbs_only} * uint64_t{pic_height_map + 1} * 16;
  const uint64_t crop_x = uint64_t{crop_left + crop_right} * crop_unit_x;
  const uint64_t crop_y = uint64_t{crop_top + crop_bottom} * crop_unit_y;
  if (crop_x >= w || crop_y >= h) return false;
  const uint64_t final_w = w - crop_x, final_h = h - crop_y;
  if (final_w == 0 || final_h == 0 || final_w > hardware::VideoFormat::kMaxDimension || final_h > hardware::VideoFormat::kMaxDimension) return false;
  *out_width = static_cast<uint32_t>(final_w);
  *out_height = static_cast<uint32_t>(final_h);
  if (out_frame_us) {
    // VUI: timing_info gives the frame rate of streams that carry no container timestamps.
    uint32_t vui = 0;
    if (br.bit(&vui) && vui) {
      uint32_t flag = 0;
      if (br.bit(&flag) && flag) {
        uint32_t idc = 0;
        if (!br.bits(8, &idc)) return true;
        if (idc == 255) {
          uint32_t sar_w = 0, sar_h = 0;
          if (!br.bits(16, &sar_w) || !br.bits(16, &sar_h)) return true;
        }
      }
      if (!br.bit(&flag)) return true;
      if (flag && !br.bit(&flag)) return true;
      if (!br.bit(&flag)) return true;
      if (flag) {
        uint32_t v = 0;
        if (!br.bits(3, &v) || !br.bit(&flag)) return true;
        if (flag) {
          if (!br.bits(8, &v) || !br.bits(8, &v) || !br.bits(8, &v)) return true;
        }
      }
      if (!br.bit(&flag)) return true;
      if (flag) {
        uint32_t a = 0, b = 0;
        if (!br.ue(&a) || !br.ue(&b)) return true;
      }
      if (!br.bit(&flag)) return true;
      if (flag) {
        uint32_t ticks = 0, scale = 0;
        if (!br.bits(32, &ticks) || !br.bits(32, &scale)) return true;
        if (ticks > 0 && scale > 0) {
          const uint64_t us = uint64_t{ticks} * 2 * 1000000 / scale;
          if (us > 0 && us < 1000000) *out_frame_us = static_cast<int64_t>(us);
        }
      }
    }
  }
  return true;
}

struct MpegAudioHeader {
  uint32_t frame_len = 0;
  uint32_t rate = 0;
  uint8_t channels = 0;
  uint32_t samples = 0;
  uint8_t layer = 0;
  uint8_t version = 0;
};

bool parse_mpeg_audio_header(const uint8_t* h, MpegAudioHeader* out) {
  if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return false;
  const uint8_t version = (h[1] >> 3) & 3;
  const uint8_t layer_bits = (h[1] >> 1) & 3;
  if (version == 1 || layer_bits == 0) return false;
  const uint8_t layer = static_cast<uint8_t>(4 - layer_bits);   // 1, 2 or 3
  const uint8_t bitrate_index = (h[2] >> 4) & 0xF;
  const uint8_t rate_index = (h[2] >> 2) & 3;
  if (bitrate_index == 0 || bitrate_index == 15 || rate_index == 3) return false;
  const bool mpeg1 = version == 3;
  static const uint16_t kBitrates[3][2][15] = {
      {{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448}, {0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256}},
      {{0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384}, {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}},
      {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}, {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}}};
  const uint16_t kbps = kBitrates[layer - 1][mpeg1 ? 0 : 1][bitrate_index];
  static const uint32_t kRates[3] = {44100, 48000, 32000};
  uint32_t rate = kRates[rate_index];
  if (version == 2) rate /= 2;
  else if (version == 0) rate /= 4;
  const uint32_t bitrate = uint32_t{kbps} * 1000;
  if (bitrate == 0 || rate == 0) return false;
  const uint32_t padding = (h[2] >> 1) & 1;
  uint32_t frame_len = 0;
  uint32_t samples = 0;
  if (layer == 1) {
    frame_len = (12 * bitrate / rate + padding) * 4;
    samples = 384;
  } else if (layer == 2) {
    frame_len = 144 * bitrate / rate + padding;
    samples = 1152;
  } else {
    frame_len = (mpeg1 ? 144u : 72u) * bitrate / rate + padding;
    samples = mpeg1 ? 1152 : 576;
  }
  if (frame_len < 4 || frame_len > 10000) return false;
  out->frame_len = frame_len;
  out->rate = rate;
  out->channels = ((h[3] >> 6) & 3) == 3 ? 1 : 2;
  out->samples = samples;
  out->layer = layer;
  out->version = version;
  return true;
}

const uint32_t kAacRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

bool parse_adts_header(const uint8_t* h, uint32_t* frame_len, uint32_t* rate, uint8_t* channels, uint8_t* profile, uint8_t* rate_index) {
  if (h[0] != 0xFF || (h[1] & 0xF6) != 0xF0) return false;
  if ((h[1] & 0x08) != 0) return false;   // layer is 00 in ADTS
  const uint8_t idx = (h[2] >> 2) & 0xF;
  if (idx >= 13) return false;
  const uint32_t length = ((uint32_t{h[3]} & 3) << 11) | (uint32_t{h[4]} << 3) | (h[5] >> 5);
  const uint32_t header = (h[1] & 1) ? 7 : 9;
  if (length <= header || length > 8192) return false;
  *frame_len = length;
  *rate = kAacRates[idx];
  *channels = static_cast<uint8_t>(((h[2] & 1) << 2) | (h[3] >> 6));
  *profile = static_cast<uint8_t>((h[2] >> 6) & 3);
  *rate_index = idx;
  return *channels > 0 && *channels <= 7;
}

bool video_type_for_ts(uint8_t type, hardware::VideoCodec* codec) {
  switch (type) {
    case 0x01:
    case 0x02: *codec = hardware::VideoCodec::Mpeg2; return true;
    case 0x10: *codec = hardware::VideoCodec::Mpeg4; return true;
    case 0x1B: *codec = hardware::VideoCodec::H264; return true;
    case 0x24: *codec = hardware::VideoCodec::Hevc; return true;
    default: return false;
  }
}

bool audio_type_for_ts(uint8_t type, ContainerAudioCodec* codec) {
  switch (type) {
    case 0x03:
    case 0x04: *codec = ContainerAudioCodec::MpegAudio; return true;
    case 0x0F: *codec = ContainerAudioCodec::Aac; return true;
    default: return false;
  }
}

bool parse_pat(const uint8_t* section, uint64_t len, uint16_t* pmt_pid) {
  if (len < 12 || section[0] != 0x00) return false;
  const uint64_t section_length = ((uint32_t{section[1]} & 0x0F) << 8) | section[2];
  if (section_length < 9 || section_length + 3 > len) return false;
  const uint64_t end = 3 + section_length - 4;
  for (uint64_t p = 8; p + 4 <= end; p += 4) {
    const uint16_t program = be16(section + p);
    const uint16_t pid = be16(section + p + 2) & 0x1FFF;
    if (program != 0 && pid != 0 && pid != 0x1FFF) {
      *pmt_pid = pid;
      return true;
    }
  }
  return false;
}

bool parse_pmt(const uint8_t* section, uint64_t len, uint16_t* video_pid, hardware::VideoCodec* codec, uint16_t* audio_pid, uint8_t* audio_type) {
  if (len < 16 || section[0] != 0x02) return false;
  const uint64_t section_length = ((uint32_t{section[1]} & 0x0F) << 8) | section[2];
  if (section_length < 13 || section_length + 3 > len) return false;
  const uint64_t end = 3 + section_length - 4;
  const uint64_t program_info = be16(section + 10) & 0x0FFF;
  uint64_t p = 12 + program_info;
  if (p > end) return false;
  bool have_video = false, have_audio = false;
  while (p + 5 <= end) {
    const uint8_t stream_type = section[p];
    const uint16_t pid = be16(section + p + 1) & 0x1FFF;
    const uint64_t info_len = be16(section + p + 3) & 0x0FFF;
    if (p + 5 + info_len > end) break;
    hardware::VideoCodec vc;
    if (!have_video && video_type_for_ts(stream_type, &vc) && pid != 0 && pid != 0x1FFF) {
      *video_pid = pid;
      *codec = vc;
      have_video = true;
    }
    ContainerAudioCodec ac;
    if (!have_audio && audio_type_for_ts(stream_type, &ac) && pid != 0 && pid != 0x1FFF) {
      *audio_pid = pid;
      *audio_type = stream_type;
      have_audio = true;
    }
    p += 5 + info_len;
  }
  return have_video;
}

bool is_ts_header(const uint8_t* head, uint64_t size, uint32_t* packet_size, uint32_t* sync_offset) {
  struct Candidate {
    uint32_t size, sync;
  };
  const Candidate candidates[] = {{188, 0}, {192, 4}, {204, 0}};
  for (const Candidate& c : candidates) {
    if (size < c.size) continue;
    if (head[c.sync] != 0x47) continue;
    bool second_ok = size < c.size * 2 || head[c.size + c.sync] == 0x47;
    bool third_ok = size < c.size * 3 || head[c.size * 2 + c.sync] == 0x47;
    if (second_ok && third_ok) {
      *packet_size = c.size;
      *sync_offset = c.sync;
      return true;
    }
  }
  return false;
}

}  // namespace

MpegStreamFile::MpegStreamFile(allocators::IAllocator& allocator)
    : VideoContainerFile(allocator),
      config_(allocator),
      video_chunks_(allocator),
      video_(allocator),
      audio_chunks_(allocator),
      audio_(allocator),
      audio_track_(allocator) {}

MpegStreamFile::~MpegStreamFile() = default;

bool MpegStreamFile::InputStream::append_chunk(uint64_t offset, uint64_t size) {
  if (size == 0) return true;
  if (size > UINT32_MAX) return false;
  if (offset > UINT64_MAX - size || total > UINT64_MAX - size) return false;
  if (chunks.count() > 0) {
    Chunk& last = chunks[chunks.count() - 1];
    if (last.offset + last.size == offset && uint64_t{last.size} + size <= UINT32_MAX) {
      last.size += static_cast<uint32_t>(size);
      total += size;
      return true;
    }
  }
  if (!chunks.push_back(Chunk{offset, static_cast<uint32_t>(size)})) return false;
  if (!starts.push_back(total)) return false;
  total += size;
  return true;
}

void MpegStreamFile::clear() {
  codec_ = hardware::VideoCodec::Mpeg2;
  width_ = height_ = 0;
  duration_us_ = 0;
  time_base_us_ = 0;
  audio_frame_us_ = 0;
  has_audio_ = false;
  audio_codec_ = ContainerAudioCodec::Unknown;
  config_.clear();
  video_chunks_.clear();
  video_.clear();
  audio_chunks_.clear();
  audio_.clear();
  audio_track_.samples.clear();
  audio_track_.config.clear();
  audio_track_.codec = ContainerAudioCodec::Unknown;
  audio_track_.sample_rate = 0;
  audio_track_.channels = 0;
  audio_track_.duration_us = 0;
}

const ContainerSample& MpegStreamFile::video_sample(uint32_t index) const {
  if (index >= video_.count()) return empty_sample_;
  return video_[index].info;
}

bool MpegStreamFile::open_as(IByteSource& source, VideoFileFormat format) {
  clear();
  if (format == VideoFileFormat::MpegTs) return scan_ts(source);
  if (format == VideoFileFormat::MpegPs) return scan_ps(source);
  if (format == VideoFileFormat::MpegVideo) return scan_raw(source);
  return false;
}

bool MpegStreamFile::open(IByteSource& source) {
  clear();
  uint8_t head[612] = {};
  const uint64_t want = source.size() < sizeof(head) ? source.size() : sizeof(head);
  if (want < 4 || source.read(0, ByteView(head, want)) != want) return false;
  uint32_t pkt_size = 0, sync = 0;
  if (is_ts_header(head, want, &pkt_size, &sync)) return scan_ts(source);
  if (head[0] == 0 && head[1] == 0 && head[2] == 1 && head[3] == 0xBA) return scan_ps(source);
  return scan_raw(source);
}

int64_t MpegStreamFile::point_time(const InputStream& input, uint64_t start, uint64_t end, int64_t* pts, int64_t* dts, bool allow_previous) {
  *pts = -1;
  *dts = -1;
  if (input.points.count() == 0) return -1;
  // First point at or after start: binary search.
  uint64_t lo = 0, hi = input.points.count();
  while (lo < hi) {
    const uint64_t mid = lo + (hi - lo) / 2;
    if (input.points[mid].pos < start) lo = mid + 1;
    else hi = mid;
  }
  for (uint64_t i = lo; i < input.points.count() && input.points[i].pos < end; ++i) {
    const Point& p = input.points[i];
    if (p.pts_us >= 0 || p.dts_us >= 0) {
      *pts = p.pts_us >= 0 ? p.pts_us : p.dts_us;
      *dts = p.dts_us >= 0 ? p.dts_us : *pts;
      return *pts;
    }
  }
  if (!allow_previous) return -1;
  // Else the last point at or before start.
  uint64_t i = lo;
  while (i > 0) {
    --i;
    const Point& p = input.points[i];
    if (p.pts_us >= 0 || p.dts_us >= 0) {
      *pts = p.pts_us >= 0 ? p.pts_us : p.dts_us;
      *dts = p.dts_us >= 0 ? p.dts_us : *pts;
      return *pts;
    }
  }
  return -1;
}

bool MpegStreamFile::make_video_samples(IByteSource& source, const InputStream& input, List<RawSample>& raw, int64_t default_frame_us) {
  (void)source;
  if (raw.count() == 0) return false;
  for (uint64_t i = 0; i < raw.count(); ++i) raw[i].pts_us = raw[i].dts_us = -1;
  // Each PES timestamp belongs to the first picture that starts at or after the PES payload starts.
  for (uint64_t pi = 0; pi < input.points.count(); ++pi) {
    const Point& p = input.points[pi];
    if (p.pts_us < 0 && p.dts_us < 0) continue;
    uint64_t lo = 0, hi = raw.count();
    while (lo < hi) {
      const uint64_t mid = lo + (hi - lo) / 2;
      if (raw[mid].start < p.pos) lo = mid + 1;
      else hi = mid;
    }
    if (lo >= raw.count()) continue;
    if (raw[lo].pts_us >= 0) continue;
    raw[lo].pts_us = p.pts_us >= 0 ? p.pts_us : p.dts_us;
    raw[lo].dts_us = p.dts_us >= 0 ? p.dts_us : raw[lo].pts_us;
  }
  int64_t guess = default_frame_us;
  if (guess <= 0) {
    int64_t d = 0;
    for (uint64_t i = 1; i < input.points.count(); ++i) {
      const int64_t a = input.points[i].pts_us, b = input.points[i - 1].pts_us;
      if (a >= 0 && b >= 0 && a > b && (d == 0 || a - b < d)) d = a - b;
    }
    guess = d > 0 ? d : 33333;
  }
  bool temporal = raw.count() > 0;
  for (uint64_t i = 0; i < raw.count(); ++i)
    if (!raw[i].has_temporal) temporal = false;
  List<uint32_t> order(allocator_);
  if (temporal) {
    uint32_t base = 0, max_temp = 0;
    for (uint64_t i = 0; i < raw.count(); ++i) {
      const uint32_t t = raw[i].temporal_ref;
      uint32_t d = 0;
      if (i == 0) {
        max_temp = t;
        d = t;
      } else if (t == 0 && max_temp > 0) {
        base += max_temp + 1;
        max_temp = 0;
        d = base;
      } else {
        d = base + t;
        if (t > max_temp) max_temp = t;
      }
      if (!order.push_back(d)) return false;
    }
    int64_t fitted = 0;
    for (uint64_t i = 0; i < raw.count() && fitted == 0; ++i) {
      if (raw[i].pts_us < 0) continue;
      for (uint64_t j = i + 1; j < raw.count(); ++j) {
        if (raw[j].pts_us < 0 || order[j] == order[i]) continue;
        const int64_t dp = raw[j].pts_us - raw[i].pts_us;
        const int64_t di = static_cast<int64_t>(order[j]) - static_cast<int64_t>(order[i]);
        if ((dp > 0) == (di > 0)) {
          const int64_t unit = dp / di;
          if (unit > 1000) {
            fitted = unit;
            break;
          }
        }
      }
    }
    if (fitted > 0) guess = fitted;
    for (uint64_t i = 0; i < raw.count(); ++i) {
      if (raw[i].pts_us >= 0) continue;
      bool found = false;
      int64_t best_dist = INT64_MAX, best_pts = 0;
      int64_t best_order = 0;
      for (uint64_t j = 0; j < raw.count(); ++j) {
        if (raw[j].pts_us < 0) continue;
        const int64_t dist = static_cast<int64_t>(order[i]) - static_cast<int64_t>(order[j]);
        const int64_t absdist = static_cast<int64_t>(dist < 0 ? -dist : dist);
        if (absdist < best_dist) {
          best_dist = static_cast<int64_t>(absdist);
          best_pts = raw[j].pts_us;
          best_order = static_cast<int64_t>(order[j]);
          found = true;
        }
      }
      const int64_t target = static_cast<int64_t>(order[i]);
      raw[i].pts_us = found ? best_pts + (target - best_order) * guess : target * guess;
      raw[i].dts_us = raw[i].pts_us;
    }
  } else {
    for (uint64_t i = 0; i < raw.count(); ++i) {
      if (raw[i].pts_us < 0) {
        raw[i].pts_us = i > 0 ? raw[i - 1].pts_us + guess : 0;
        raw[i].dts_us = raw[i].pts_us;
      }
    }
  }
  int64_t min_pts = INT64_MAX;
  for (uint64_t i = 0; i < raw.count(); ++i)
    if (raw[i].pts_us < min_pts) min_pts = raw[i].pts_us;
  if (min_pts == INT64_MAX) min_pts = 0;
  time_base_us_ = min_pts;

  // A frame duration from the timestamps when there are some, else the stream's own rate.
  int64_t frame_us = 0;
  for (uint64_t i = 1; i < raw.count(); ++i) {
    const int64_t d = raw[i].pts_us - raw[i - 1].pts_us;
    if (d > 1000 && (frame_us == 0 || d < frame_us)) frame_us = d;
  }
  if (frame_us <= 0) frame_us = guess > 0 ? guess : 33333;

  video_chunks_.clear();
  video_.clear();
  for (uint64_t i = 0; i < raw.count(); ++i) {
    const RawSample& s = raw[i];
    if (s.end <= s.start || input.chunks.count() == 0) continue;
    const uint64_t length = s.end - s.start;
    if (length > kMaxSampleBytes || length > UINT32_MAX) return false;

    uint64_t lo = 0, hi = input.chunks.count();
    while (lo < hi) {
      const uint64_t mid = lo + (hi - lo) / 2;
      if (input.starts[mid] + input.chunks[mid].size <= s.start) lo = mid + 1;
      else hi = mid;
    }
    const uint32_t chunk_begin = static_cast<uint32_t>(video_chunks_.count());
    uint32_t chunk_count = 0;
    for (uint64_t ci = lo; ci < input.chunks.count() && input.starts[ci] < s.end; ++ci) {
      const uint64_t c_start = input.starts[ci];
      const uint64_t c_end = c_start + input.chunks[ci].size;
      const uint64_t a = s.start > c_start ? s.start : c_start;
      const uint64_t b = s.end < c_end ? s.end : c_end;
      if (b <= a) continue;
      if (!video_chunks_.push_back(Chunk{input.chunks[ci].offset + (a - c_start), static_cast<uint32_t>(b - a)})) return false;
      ++chunk_count;
    }
    if (chunk_count == 0) continue;
    StoredSample out;
    out.info.offset = video_chunks_[chunk_begin].offset;
    out.info.size = static_cast<uint32_t>(length);
    out.info.pts_us = s.pts_us - min_pts;
    out.info.dts_us = s.dts_us - min_pts;
    out.info.keyframe = s.keyframe;
    out.chunk_begin = chunk_begin;
    out.chunk_count = chunk_count;
    if (!video_.push_back(out)) return false;
  }
  if (video_.count() == 0) return false;
  int64_t max_pts = 0;
  for (uint64_t i = 0; i < video_.count(); ++i)
    if (video_[i].info.pts_us > max_pts) max_pts = video_[i].info.pts_us;
  duration_us_ = max_pts + frame_us;
  return true;
}

bool MpegStreamFile::make_audio_samples(IByteSource& source, const InputStream& input, List<RawSample>& raw, ContainerAudioCodec codec, uint32_t rate,
                                        uint8_t channels) {
  (void)source;
  if (raw.count() == 0 || rate == 0 || channels == 0) return false;
  const int64_t frame_us = audio_frame_us_ > 0 ? audio_frame_us_ : 24000;
  for (uint64_t i = 0; i < raw.count(); ++i) raw[i].pts_us = raw[i].dts_us = -1;
  for (uint64_t pi = 0; pi < input.points.count(); ++pi) {
    const Point& p = input.points[pi];
    if (p.pts_us < 0 && p.dts_us < 0) continue;
    uint64_t lo = 0, hi = raw.count();
    while (lo < hi) {
      const uint64_t mid = lo + (hi - lo) / 2;
      if (raw[mid].start < p.pos) lo = mid + 1;
      else hi = mid;
    }
    if (lo >= raw.count() || raw[lo].pts_us >= 0) continue;
    raw[lo].pts_us = p.pts_us >= 0 ? p.pts_us : p.dts_us;
    raw[lo].dts_us = p.dts_us >= 0 ? p.dts_us : raw[lo].pts_us;
  }
  for (uint64_t i = 0; i < raw.count(); ++i) {
    if (raw[i].pts_us < 0) {
      raw[i].pts_us = i > 0 ? raw[i - 1].pts_us + frame_us : 0;
      raw[i].dts_us = raw[i].pts_us;
    }
  }
  audio_chunks_.clear();
  audio_.clear();
  audio_track_.samples.clear();
  audio_track_.codec = codec;
  audio_track_.sample_rate = rate;
  audio_track_.channels = channels;
  for (uint64_t i = 0; i < raw.count(); ++i) {
    RawSample s = raw[i];
    if (s.end <= s.start) continue;
    int64_t pts = s.pts_us - time_base_us_;
    if (pts < 0) pts = 0;
    int64_t dts = s.dts_us - time_base_us_;
    if (dts < 0) dts = pts;

    const uint64_t length = s.end - s.start;
    if (length > kMaxSampleBytes || length > UINT32_MAX) return false;
    uint64_t lo = 0, hi = input.chunks.count();
    while (lo < hi) {
      const uint64_t mid = lo + (hi - lo) / 2;
      if (input.starts[mid] + input.chunks[mid].size <= s.start) lo = mid + 1;
      else hi = mid;
    }
    const uint32_t chunk_begin = static_cast<uint32_t>(audio_chunks_.count());
    uint32_t chunk_count = 0;
    for (uint64_t ci = lo; ci < input.chunks.count() && input.starts[ci] < s.end; ++ci) {
      const uint64_t c_start = input.starts[ci];
      const uint64_t c_end = c_start + input.chunks[ci].size;
      const uint64_t a = s.start > c_start ? s.start : c_start;
      const uint64_t b = s.end < c_end ? s.end : c_end;
      if (b <= a) continue;
      if (!audio_chunks_.push_back(Chunk{input.chunks[ci].offset + (a - c_start), static_cast<uint32_t>(b - a)})) return false;
      ++chunk_count;
    }
    if (chunk_count == 0) continue;
    StoredSample out;
    out.info.offset = audio_chunks_[chunk_begin].offset;
    out.info.size = static_cast<uint32_t>(length);
    out.info.pts_us = pts;
    out.info.dts_us = dts;
    out.info.keyframe = true;
    out.chunk_begin = chunk_begin;
    out.chunk_count = chunk_count;
    if (!audio_.push_back(out) || !audio_track_.samples.push_back(out.info)) return false;
  }
  if (audio_.count() == 0) return false;
  int64_t max_pts = 0;
  for (uint64_t i = 0; i < audio_.count(); ++i)
    if (audio_[i].info.pts_us > max_pts) max_pts = audio_[i].info.pts_us;
  audio_track_.duration_us = max_pts + frame_us;
  return true;
}

bool MpegStreamFile::read_stored(IByteSource& source, const List<Chunk>& chunks, const StoredSample& sample, ByteBuffer* out) {
  out->clear();
  if (sample.info.size > kMaxSampleBytes) return false;
  if (!out->put_zeros(sample.info.size)) return false;
  ByteView dest = out->writable_view();
  uint64_t done = 0;
  for (uint32_t i = 0; i < sample.chunk_count; ++i) {
    const uint64_t idx = uint64_t{sample.chunk_begin} + i;
    if (idx >= chunks.count()) return false;
    const Chunk& c = chunks[idx];
    if (c.size > dest.size() - done) return false;
    if (source.read(c.offset, dest.subview(done, c.size)) != c.size) return false;
    done += c.size;
  }
  return done == sample.info.size;
}

bool MpegStreamFile::read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const {
  if (index >= video_.count() || !out) return false;
  return read_stored(source, video_chunks_, video_[index], out);
}

bool MpegStreamFile::read_audio_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const {
  if (index >= audio_.count() || !out) return false;
  return read_stored(source, audio_chunks_, audio_[index], out);
}

bool MpegStreamFile::parse_video(IByteSource& source, const InputStream& input, hardware::VideoCodec codec) {
  (void)source;
  if (input.total == 0) return false;
  codec_ = codec;
  List<RawSample> raw(allocator_);
  int64_t frame_us = 0;
  bool ok = false;
  switch (codec) {
    case hardware::VideoCodec::Mpeg2: ok = parse_video_mpeg12(source, input, &raw, &frame_us); break;
    case hardware::VideoCodec::Mpeg4: ok = parse_video_mpeg4(source, input, &raw, &frame_us); break;
    case hardware::VideoCodec::H264: ok = parse_video_h264(source, input, &raw, &frame_us); break;
    case hardware::VideoCodec::Hevc: ok = parse_video_hevc(source, input, &raw, &frame_us); break;
    default: break;
  }
  if (!ok || raw.count() == 0) return false;
  return make_video_samples(source, input, raw, frame_us);
}

bool MpegStreamFile::parse_video_mpeg12(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us) {
  LogicalSource ls(source, input.chunks, input.starts, input.total);
  uint64_t pos = 0, code_pos = 0;
  uint8_t code = 0;
  uint64_t current_start = 0;
  bool have_current = false, have_picture = false, current_key = false;
  uint32_t current_temp = 0;
  bool current_has_temp = false;
  auto close_current = [&](uint64_t end) -> bool {
    bool ok = true;
    if (have_current && have_picture && end > current_start) {
      RawSample s;
      s.start = current_start;
      s.end = end;
      s.keyframe = current_key;
      s.temporal_ref = current_temp;
      s.has_temporal = current_has_temp;
      ok = raw->push_back(s);
    }
    have_current = false;
    have_picture = false;
    current_key = false;
    current_has_temp = false;
    return ok;
  };
  while (ls.next_start_code(pos, input.total, &code_pos, &code)) {
    if (code == 0xB3) {   // sequence header
      if (have_current && have_picture) {
        if (!close_current(code_pos)) return false;
      }
      if (!have_current) {
        current_start = code_pos;
        have_current = true;
      }
      uint8_t b[4] = {};
      if (ls.read_small(code_pos + 4, b, 4)) {
        const uint32_t w = (uint32_t{b[0]} << 4) | (b[1] >> 4);
        const uint32_t h = ((uint32_t{b[1]} & 0x0F) << 8) | b[2];
        if (w > 0 && h > 0) {
          width_ = w;
          height_ = h;
        }
        static const int64_t kDur[9] = {0, 41708, 41667, 40000, 33367, 33333, 20000, 16683, 16667};
        if (b[3] & 0x0F) *frame_us = kDur[b[3] & 0x0F];
      }
    } else if (code == 0xB5) {   // extension: sequence extension carries size and frame-rate extensions
      uint8_t ext[6] = {};
      if (ls.read_small(code_pos + 4, ext, 6)) {
        uint64_t v = 0;
        for (int i = 0; i < 6; ++i) v = (v << 8) | ext[i];
        if (((v >> 44) & 0x0F) == 1) {
          const uint32_t h_ext = static_cast<uint32_t>((v >> 31) & 3);
          const uint32_t v_ext = static_cast<uint32_t>((v >> 29) & 3);
          if (h_ext) width_ = (width_ & 0x0FFF) | (h_ext << 12);
          if (v_ext) height_ = (height_ & 0x0FFF) | (v_ext << 12);
          const uint32_t n = static_cast<uint32_t>((v >> 5) & 3);
          const uint32_t d = static_cast<uint32_t>(v & 0x1F);
          if (*frame_us > 0 && (n != 0 || d != 0)) *frame_us = *frame_us * static_cast<int64_t>(d + 1) / static_cast<int64_t>(n + 1);
        }
      }
    } else if (code == 0xB8) {   // GOP header
      if (have_current && have_picture) {
        if (!close_current(code_pos)) return false;
      }
      if (!have_current) {
        current_start = code_pos;
        have_current = true;
      }
    } else if (code == 0x00) {   // picture header
      if (have_current && have_picture) {
        if (!close_current(code_pos)) return false;
      }
      if (!have_current) {
        current_start = code_pos;
        have_current = true;
      }
      have_picture = true;
      uint8_t b[2] = {};
      if (ls.read_small(code_pos + 4, b, 2)) {
        current_temp = (uint32_t{b[0]} << 2) | (b[1] >> 6);
        current_has_temp = true;
        const uint8_t picture_type = (b[1] >> 3) & 7;
        if (picture_type == 1) current_key = true;
      }
    }
    pos = code_pos + 4;
  }
  if (have_current && have_picture && input.total > current_start) {
    RawSample s;
    s.start = current_start;
    s.end = input.total;
    s.keyframe = current_key;
    s.temporal_ref = current_temp;
    s.has_temporal = current_has_temp;
    if (!raw->push_back(s)) return false;
  }
  return raw->count() > 0;
}

bool MpegStreamFile::parse_video_mpeg4(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us) {
  LogicalSource ls(source, input.chunks, input.starts, input.total);
  uint64_t pos = 0, code_pos = 0;
  uint8_t code = 0;
  uint64_t current_start = 0;
  bool have_current = false, have_vop = false, current_key = false;
  auto close_current = [&](uint64_t end) -> bool {
    bool ok = true;
    if (have_current && have_vop && end > current_start) ok = raw->push_back(RawSample{current_start, end, current_key, 0, 0});
    have_current = false;
    have_vop = false;
    current_key = false;
    return ok;
  };
  while (ls.next_start_code(pos, input.total, &code_pos, &code)) {
    if (code == 0xB6) {   // VOP
      if (have_current && have_vop) {
        if (!close_current(code_pos)) return false;
      }
      if (!have_current) {
        current_start = code_pos;
        have_current = true;
      }
      have_vop = true;
      uint8_t b = 0;
      if (ls.read_small(code_pos + 4, &b, 1)) {
        const uint8_t coding_type = (b >> 6) & 3;
        if (coding_type == 0) current_key = true;
      }
    } else if ((code == 0xB0 || (code >= 0x20 && code <= 0x2F)) && have_current && have_vop) {
      if (!close_current(code_pos)) return false;
      current_start = code_pos;
      have_current = true;
    }
    pos = code_pos + 4;
  }
  if (have_current && have_vop && input.total > current_start) {
    if (!raw->push_back(RawSample{current_start, input.total, current_key, 0, 0})) return false;
  }
  *frame_us = 0;
  return raw->count() > 0;
}

bool MpegStreamFile::parse_video_h264(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us) {
  LogicalSource ls(source, input.chunks, input.starts, input.total);
  uint64_t pos = 0, code_pos = 0;
  uint8_t code = 0;
  uint64_t current_start = 0;
  bool have_current = false, have_vcl = false, current_key = false;
  auto close_current = [&](uint64_t end) -> bool {
    bool ok = true;
    if (have_current && have_vcl && end > current_start) ok = raw->push_back(RawSample{current_start, end, current_key, 0, 0});
    have_current = false;
    have_vcl = false;
    current_key = false;
    return ok;
  };
  while (ls.next_start_code(pos, input.total, &code_pos, &code)) {
    const uint8_t nal_type = code & 0x1F;
    if (!have_current) {
      current_start = raw->count() == 0 ? start_with_leading_zero(ls, code_pos) : code_pos;
      have_current = true;
      have_vcl = false;
      current_key = false;
    } else {
      bool boundary = false;
      if ((nal_type == 6 || nal_type == 7 || nal_type == 8 || nal_type == 9) && have_vcl) boundary = true;
      if (nal_type >= 1 && nal_type <= 5 && have_vcl) {
        uint32_t first_mb = 1;
        if (h264_first_mb(ls, code_pos + 4, input.total, &first_mb) && first_mb == 0) boundary = true;
      }
      if (boundary) {
        if (!close_current(code_pos)) return false;
        current_start = code_pos;
        have_current = true;
        have_vcl = false;
        current_key = false;
      }
    }
    if (nal_type >= 1 && nal_type <= 5) {
      have_vcl = true;
      if (nal_type == 5) current_key = true;
    } else if (nal_type == 7) {
      uint32_t w = 0, h = 0;
      if ((width_ == 0 || height_ == 0) && parse_h264_sps(ls, code_pos + 4, input.total, &w, &h, frame_us)) {
        width_ = w;
        height_ = h;
      }
    }
    pos = code_pos + 4;
  }
  if (have_current && have_vcl && input.total > current_start) {
    if (!raw->push_back(RawSample{current_start, input.total, current_key, 0, 0})) return false;
  }
  return raw->count() > 0;
}

bool MpegStreamFile::parse_video_hevc(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us) {
  LogicalSource ls(source, input.chunks, input.starts, input.total);
  uint64_t pos = 0, code_pos = 0;
  uint8_t code = 0;
  uint64_t current_start = 0;
  bool have_current = false, have_vcl = false, current_key = false;
  auto close_current = [&](uint64_t end) -> bool {
    bool ok = true;
    if (have_current && have_vcl && end > current_start) ok = raw->push_back(RawSample{current_start, end, current_key, 0, 0});
    have_current = false;
    have_vcl = false;
    current_key = false;
    return ok;
  };
  while (ls.next_start_code(pos, input.total, &code_pos, &code)) {
    if (code_pos + 5 > input.total) break;
    uint8_t second = 0;
    if (!ls.read_small(code_pos + 4, &second, 1)) break;
    const uint8_t nal_type = static_cast<uint8_t>((code >> 1) & 0x3F);
    if (!have_current) {
      current_start = raw->count() == 0 ? start_with_leading_zero(ls, code_pos) : code_pos;
      have_current = true;
      have_vcl = false;
      current_key = false;
    } else {
      bool boundary = false;
      if ((nal_type == 32 || nal_type == 33 || nal_type == 34 || nal_type == 35 || nal_type == 39) && have_vcl) boundary = true;
      if (nal_type <= 31 && have_vcl) {
        uint8_t first = 0;
        if (ls.read_small(code_pos + 5, &first, 1) && (first & 0x80) != 0) boundary = true;
      }
      if (boundary) {
        if (!close_current(code_pos)) return false;
        current_start = code_pos;
        have_current = true;
        have_vcl = false;
        current_key = false;
      }
    }
    if (nal_type <= 31) {
      have_vcl = true;
      if (nal_type >= 16 && nal_type <= 23) current_key = true;
    }
    pos = code_pos + 5;
  }
  if (have_current && have_vcl && input.total > current_start) {
    if (!raw->push_back(RawSample{current_start, input.total, current_key, 0, 0})) return false;
  }
  *frame_us = 0;
  return raw->count() > 0;
}

bool MpegStreamFile::parse_audio(IByteSource& source, const InputStream& input, ContainerAudioCodec codec, List<RawSample>* raw, ContainerAudioCodec* found,
                                 uint32_t* rate, uint8_t* channels, int64_t* frame_us) {
  LogicalSource ls(source, input.chunks, input.starts, input.total);
  uint64_t pos = 0;
  uint32_t first_rate = 0, frame_duration = 24000;
  uint8_t first_channels = 0;
  bool have = false;
  if (codec == ContainerAudioCodec::MpegAudio) {
    while (pos + 4 <= input.total) {
      uint8_t h[4] = {};
      if (!ls.read_small(pos, h, 4)) break;
      MpegAudioHeader mh;
      if (!parse_mpeg_audio_header(h, &mh)) {
        ++pos;
        continue;
      }
      if (pos + mh.frame_len > input.total) break;
      if (!raw->push_back(RawSample{pos, pos + mh.frame_len, true, 0, 0})) return false;
      if (!have) {
        first_rate = mh.rate;
        first_channels = mh.channels;
        frame_duration = static_cast<uint32_t>(uint64_t{mh.samples} * 1000000 / mh.rate);
        have = true;
      }
      pos += mh.frame_len;
    }
    *found = ContainerAudioCodec::MpegAudio;
  } else if (codec == ContainerAudioCodec::Aac) {
    while (pos + 7 <= input.total) {
      uint8_t h[7] = {};
      if (!ls.read_small(pos, h, 7)) break;
      uint32_t length = 0, r = 0;
      uint8_t ch = 0, profile = 0, rate_index = 0;
      if (!parse_adts_header(h, &length, &r, &ch, &profile, &rate_index)) {
        ++pos;
        continue;
      }
      if (pos + length > input.total) break;
      if (!raw->push_back(RawSample{pos, pos + length, true, 0, 0})) return false;
      if (!have) {
        first_rate = r;
        *channels = ch;
        frame_duration = 1024u * 1000000u / r;
        have = true;
      }
      pos += length;
    }
    *found = ContainerAudioCodec::Aac;
  } else {
    return false;
  }
  if (!have) return false;
  *rate = first_rate;
  if (codec == ContainerAudioCodec::MpegAudio) *channels = first_channels;
  *frame_us = frame_duration;
  audio_frame_us_ = frame_duration;
  return raw->count() > 0;
}

// ---------------------------------------------------------------------------------------------------------------
// MPEG transport stream

namespace {

struct TsCollector {
  bool have_pes = false;
  bool in_header = false;
  bool bad = false;
  uint8_t hdr[24] = {};
  uint8_t hdr_have = 0, hdr_need = 9, skip_after = 0;
  int64_t pts = -1, dts = -1;
  bool point_pushed = false;
  int last_cc = -1;

  void start_pes() {
    have_pes = true;
    in_header = true;
    bad = false;
    hdr_have = 0;
    hdr_need = 9;
    skip_after = 0;
    pts = dts = -1;
    point_pushed = false;
  }

  bool feed(MpegStreamFile::InputStream& input, uint64_t file_offset, const uint8_t* data, uint32_t len, bool pusi) {
    if (pusi) start_pes();
    if (!have_pes || bad) return true;
    uint32_t i = 0;
    while (i < len && in_header) {
      hdr[hdr_have++] = data[i++];
      if (hdr_have == 9) {
        if (hdr[0] != 0 || hdr[1] != 0 || hdr[2] != 1) {
          bad = true;
          in_header = false;
          return true;
        }
        const uint32_t full = 9u + hdr[8];
        if (full <= 19) {
          hdr_need = static_cast<uint8_t>(full);
        } else {
          hdr_need = 19;
          skip_after = static_cast<uint8_t>(full - 19);
        }
      }
      if (hdr_have == hdr_need && in_header) {
        const uint8_t flags = (hdr[7] >> 6) & 3;
        if ((flags == 2 || flags == 3) && hdr_have >= 14) {
          pts = pts_to_us(parse_pts33(hdr + 9));
          dts = flags == 3 && hdr_have >= 19 ? pts_to_us(parse_pts33(hdr + 14)) : pts;
        }
        in_header = false;
      }
    }
    if (skip_after > 0 && i < len) {
      uint32_t skip = len - i;
      if (skip > skip_after) skip = skip_after;
      i += skip;
      skip_after = static_cast<uint8_t>(skip_after - skip);
    }
    if (i < len) {
      if (!point_pushed) {
        if (!input.points.push_back(MpegStreamFile::Point{input.total, pts, dts})) return false;
        point_pushed = true;
      }
      if (!input.append_chunk(file_offset + i, len - i)) return false;
    }
    return true;
  }
};

}  // namespace

bool MpegStreamFile::scan_ts(IByteSource& source) {
  uint8_t head[612] = {};
  const uint64_t want = source.size() < sizeof(head) ? source.size() : sizeof(head);
  if (want < 5 || source.read(0, ByteView(head, want)) != want) return false;
  uint32_t packet_size = 0, sync = 0;
  if (!is_ts_header(head, want, &packet_size, &sync)) return false;
  if (source.size() < packet_size) return false;
  CachedByteSource cache(source, allocator_, 65536);

  // First pass: PAT and PMT.
  uint16_t pmt_pid = 0xFFFF, video_pid = 0xFFFF, audio_pid = 0xFFFF;
  hardware::VideoCodec codec = hardware::VideoCodec::Mpeg2;
  uint8_t audio_stream_type = 0;
  bool have_video = false;
  uint64_t packets = source.size() / packet_size;
  uint8_t pkt[204];
  for (uint64_t p = 0; p < packets && !have_video; ++p) {
    const uint64_t at = p * packet_size;
    if (cache.read(at, ByteView(pkt, packet_size)) != packet_size) break;
    if (pkt[sync] != 0x47) continue;
    const uint16_t pid = static_cast<uint16_t>(((pkt[sync + 1] & 0x1F) << 8) | pkt[sync + 2]);
    const bool pusi = (pkt[sync + 1] & 0x40) != 0;
    if (!pusi) continue;
    const uint8_t afc = (pkt[sync + 3] >> 4) & 3;
    if ((afc & 1) == 0) continue;
    uint32_t start = 4;
    if (afc & 2) {
      const uint8_t alen = pkt[sync + 4];
      if (alen > 183) continue;
      start = 5 + alen;
    }
    if (start >= 188) continue;
    const uint8_t pointer = pkt[sync + start];
    start += 1u + pointer;
    if (start >= 188) continue;
    const uint8_t* section = pkt + sync + start;
    const uint64_t section_bytes = 188 - start;
    if (pid == 0 && pmt_pid == 0xFFFF) parse_pat(section, section_bytes, &pmt_pid);
    else if (pid == pmt_pid && pmt_pid != 0xFFFF) {
      if (parse_pmt(section, section_bytes, &video_pid, &codec, &audio_pid, &audio_stream_type)) have_video = true;
    }
  }
  if (!have_video) return false;

  InputStream video_input(allocator_), audio_input(allocator_);
  TsCollector video_state, audio_state;
  const bool want_audio = audio_pid != 0xFFFF;
  for (uint64_t p = 0; p < packets; ++p) {
    const uint64_t at = p * packet_size;
    if (cache.read(at, ByteView(pkt, packet_size)) != packet_size) break;
    if (pkt[sync] != 0x47) continue;
    const uint16_t pid = static_cast<uint16_t>(((pkt[sync + 1] & 0x1F) << 8) | pkt[sync + 2]);
    const bool is_video = pid == video_pid;
    const bool is_audio = want_audio && pid == audio_pid;
    if (!is_video && !is_audio) continue;
    const bool pusi = (pkt[sync + 1] & 0x40) != 0;
    const uint8_t afc = (pkt[sync + 3] >> 4) & 3;
    if ((afc & 1) == 0) continue;   // no payload: the continuity counter does not advance
    const uint8_t cc = pkt[sync + 3] & 0x0F;
    TsCollector& state = is_video ? video_state : audio_state;
    if (state.last_cc == cc) continue;   // duplicate packet
    const bool gap = state.last_cc >= 0 && ((state.last_cc + 1) & 0x0F) != cc;
    state.last_cc = cc;
    uint32_t start = 4;
    bool discontinuity = false;
    if (afc & 2) {
      const uint8_t alen = pkt[sync + 4];
      if (alen > 183) continue;
      if (alen > 0) discontinuity = (pkt[sync + 5] & 0x80) != 0;
      start = 5 + alen;
    }
    if (start >= 188) continue;
    if (gap && !discontinuity && !pusi) state.bad = true;
    InputStream& input = is_video ? video_input : audio_input;
    if (!state.feed(input, at + sync + start, pkt + sync + start, static_cast<uint32_t>(188 - start), pusi)) return false;
  }

  if (!parse_video(source, video_input, codec)) return false;

  if (want_audio && audio_input.total > 0) {
    ContainerAudioCodec ac = ContainerAudioCodec::Unknown;
    audio_type_for_ts(audio_stream_type, &ac);
    List<RawSample> araw(allocator_);
    ContainerAudioCodec found = ContainerAudioCodec::Unknown;
    uint32_t rate = 0;
    uint8_t channels = 0;
    int64_t frame_us = 0;
    if (parse_audio(source, audio_input, ac, &araw, &found, &rate, &channels, &frame_us)) {
      if (make_audio_samples(source, audio_input, araw, found, rate, channels)) {
        has_audio_ = true;
        audio_codec_ = found;
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// MPEG program stream

namespace {

struct PsHeader {
  uint64_t es_start = 0;
  uint64_t es_end = 0;
  int64_t pts = -1;
  int64_t dts = -1;
};

bool parse_pes_header(IByteSource& source, uint64_t body, uint64_t body_end, PsHeader* out) {
  if (body >= body_end) return false;
  uint8_t b[3] = {};
  const uint64_t avail = body_end - body;
  if (avail < 1) return false;
  if (source.read(body, ByteView(b, avail < 3 ? avail : 3)) < 1) return false;
  uint64_t header = 0;
  if ((b[0] & 0xC0) == 0x80) {   // MPEG-2 PES
    if (avail < 3 || source.read(body, ByteView(b, 3)) != 3) return false;
    const uint8_t flags = b[1];
    const uint64_t header_data = b[2];
    header = 3 + header_data;
    if (header > avail) return false;
    const uint8_t pts_flags = (flags >> 6) & 3;
    if ((pts_flags == 2 || pts_flags == 3) && header_data >= 5) {
      uint8_t p[5];
      if (source.read(body + 3, ByteView(p, 5)) != 5) return false;
      out->pts = pts_to_us(parse_pts33(p));
      out->dts = out->pts;
      if (pts_flags == 3 && header_data >= 10) {
        if (source.read(body + 8, ByteView(p, 5)) != 5) return false;
        out->dts = pts_to_us(parse_pts33(p));
      }
    }
  } else {   // MPEG-1 PES: stuffing, optional STD buffer, PTS/DTS
    uint64_t at = body;
    uint64_t guard = 0;
    while (at < body_end && guard++ < 64) {
      uint8_t x = 0;
      if (source.read(at, ByteView(&x, 1)) != 1) return false;
      if (x == 0xFF) {
        ++at;
        continue;
      }
      if ((x & 0xC0) == 0x40) {   // STD buffer scale/size
        if (at + 2 > body_end) return false;
        at += 2;
        continue;
      }
      if ((x & 0xF0) == 0x20) {
        if (at + 5 > body_end) return false;
        uint8_t p[5];
        if (source.read(at, ByteView(p, 5)) != 5) return false;
        out->pts = out->dts = pts_to_us(parse_pts33(p));
        at += 5;
        break;
      }
      if ((x & 0xF0) == 0x30) {
        if (at + 10 > body_end) return false;
        uint8_t p[5];
        if (source.read(at, ByteView(p, 5)) != 5) return false;
        out->pts = pts_to_us(parse_pts33(p));
        if (source.read(at + 5, ByteView(p, 5)) != 5) return false;
        out->dts = pts_to_us(parse_pts33(p));
        at += 10;
        break;
      }
      break;
    }
    header = at - body;
  }
  if (header > avail) return false;
  out->es_start = body + header;
  out->es_end = body_end;
  return out->es_start <= out->es_end;
}

bool find_next_ps_system_start(IByteSource& source, uint64_t from, uint64_t limit, uint64_t* found) {
  uint8_t window[4099];
  uint64_t at = from, have = 0;
  while (at < limit) {
    uint64_t want = 4096;
    if (want > limit - at) want = limit - at;
    if (want > sizeof(window) - have) want = sizeof(window) - have;
    if (want == 0) break;
    if (source.read(at, ByteView(window + have, want)) != want) return false;
    at += want;
    have += want;
    for (uint64_t i = 0; i + 3 < have; ++i) {
      if (window[i] == 0 && window[i + 1] == 0 && window[i + 2] == 1 && window[i + 3] >= 0xBA) {
        *found = at - have + i;
        return true;
      }
    }
    if (have < 3) break;
    for (uint64_t i = 0; i < 3; ++i) window[i] = window[have - 3 + i];
    have = 3;
  }
  *found = limit;
  return true;
}

bool detect_video_es(IByteSource& source, uint64_t start, uint64_t end, hardware::VideoCodec* codec) {
  uint8_t buf[128];
  uint64_t n = end - start < sizeof(buf) ? end - start : sizeof(buf);
  if (n < 4 || source.read(start, ByteView(buf, n)) != n) return false;
  for (uint64_t i = 0; i + 3 < n; ++i) {
    if (buf[i] == 0 && buf[i + 1] == 0 && buf[i + 2] == 1) {
      const uint8_t code = buf[i + 3];
      if (code == 0xB3 || code == 0xB8 || code == 0x00) {
        *codec = hardware::VideoCodec::Mpeg2;
        return true;
      }
      if (code == 0xB0 || code == 0xB6 || code == 0xB5 || (code >= 0x20 && code <= 0x2F)) {
        *codec = hardware::VideoCodec::Mpeg4;
        return true;
      }
      if ((code & 0x80) == 0) {
        const uint8_t type = code & 0x1F;
        if ((type >= 1 && type <= 9) || (type >= 12 && type <= 23)) {
          *codec = hardware::VideoCodec::H264;
          return true;
        }
      }
      return false;
    }
  }
  return false;
}

bool detect_audio_es(IByteSource& source, uint64_t start, uint64_t end, ContainerAudioCodec* codec) {
  uint8_t buf[16];
  uint64_t n = end - start < sizeof(buf) ? end - start : sizeof(buf);
  if (n < 4 || source.read(start, ByteView(buf, n)) != n) return false;
  if (buf[0] == 0xFF && (buf[1] & 0xF6) == 0xF0) {
    *codec = ContainerAudioCodec::Aac;
    return true;
  }
  MpegAudioHeader mh;
  if (parse_mpeg_audio_header(buf, &mh)) {
    *codec = ContainerAudioCodec::MpegAudio;
    return true;
  }
  return false;
}

}  // namespace

bool MpegStreamFile::scan_ps(IByteSource& source) {
  InputStream all(allocator_);
  const uint64_t total = source.size();
  if (total < 12) return false;
  // A logical source over the whole file for finding start codes.
  uint64_t off = 0;
  while (off < total) {
    uint64_t n = total - off;
    if (n > (1ull << 30)) n = 1ull << 30;
    if (!all.append_chunk(off, n)) return false;
    off += n;
  }
  LogicalSource raw_ls(source, all.chunks, all.starts, all.total);
  InputStream video_input(allocator_), audio_input(allocator_);
  uint8_t video_id = 0xFF, audio_id = 0xFF;
  hardware::VideoCodec codec = hardware::VideoCodec::Mpeg2;
  ContainerAudioCodec audio_codec = ContainerAudioCodec::Unknown;
  uint16_t rejected_video = 0, rejected_audio = 0;

  uint64_t pos = 0, code_pos = 0;
  uint8_t code = 0;
  while (raw_ls.next_start_code(pos, total, &code_pos, &code)) {
    if (code == 0xBA) {   // pack header
      uint8_t b[3] = {};
      if (code_pos + 4 > total || !raw_ls.read_small(code_pos + 4, b, total - code_pos - 4 < 3 ? total - code_pos - 4 : 3)) break;
      if ((b[0] & 0xC0) == 0x40) {
        uint8_t len_byte = 0;
        if (code_pos + 13 < total && raw_ls.read_small(code_pos + 13, &len_byte, 1)) {
          const uint64_t stuff = len_byte & 7;
          pos = code_pos + 14 + stuff;
        } else {
          pos = code_pos + 14;
        }
      } else {
        pos = code_pos + 12;
      }
    } else if (code == 0xBB || code == 0xBC) {   // system header / program stream map
      uint8_t b[2] = {};
      if (code_pos + 6 > total || !raw_ls.read_small(code_pos + 4, b, 2)) break;
      const uint64_t len = be16(b);
      pos = code_pos + 6 + len;
    } else if ((code >= 0xC0 && code <= 0xDF) || (code >= 0xE0 && code <= 0xEF)) {
      const bool is_video = code >= 0xE0;
      if (code_pos + 6 > total) break;
      uint8_t lb[2] = {};
      if (!raw_ls.read_small(code_pos + 4, lb, 2)) break;
      const uint32_t packet_length = be16(lb);
      const uint64_t body = code_pos + 6;
      uint64_t body_end = total;
      if (packet_length != 0) {
        body_end = body + packet_length;
        if (body_end > total || body_end < body) body_end = total;
      } else {
        if (!find_next_ps_system_start(source, body, total, &body_end)) return false;
      }
      PsHeader ph;
      if (parse_pes_header(source, body, body_end, &ph) && ph.es_end > ph.es_start) {
        const uint64_t es_len = ph.es_end - ph.es_start;
        if (is_video) {
          if ((video_id == 0xFF || video_id == code) && (rejected_video & (1u << (code & 0x0F))) == 0) {
            if (video_id == 0xFF) {
              hardware::VideoCodec vc;
              if (detect_video_es(source, ph.es_start, ph.es_end, &vc)) {
                video_id = code;
                codec = vc;
              } else {
                rejected_video |= static_cast<uint16_t>(1u << (code & 0x0F));
              }
            }
            if (video_id == code) {
              if (!video_input.points.push_back(Point{video_input.total, ph.pts, ph.dts})) return false;
              if (!video_input.append_chunk(ph.es_start, es_len)) return false;
            }
          }
        } else {
          if ((audio_id == 0xFF || audio_id == code) && (rejected_audio & (1u << (code & 0x0F))) == 0) {
            if (audio_id == 0xFF) {
              ContainerAudioCodec ac;
              if (detect_audio_es(source, ph.es_start, ph.es_end, &ac)) {
                audio_id = code;
                audio_codec = ac;
              } else {
                rejected_audio |= static_cast<uint16_t>(1u << (code & 0x0F));
              }
            }
            if (audio_id == code) {
              if (!audio_input.points.push_back(Point{audio_input.total, ph.pts, ph.dts})) return false;
              if (!audio_input.append_chunk(ph.es_start, es_len)) return false;
            }
          }
        }
      }
      pos = body_end > code_pos ? body_end : code_pos + 4;
    } else if (code == 0xBD || code == 0xBE || code == 0xBF) {
      uint8_t lb[2] = {};
      if (code_pos + 6 > total || !raw_ls.read_small(code_pos + 4, lb, 2)) break;
      const uint64_t len = be16(lb);
      pos = code_pos + 6 + len;
    } else {
      pos = code_pos + 4;
    }
    if (pos <= code_pos) break;
  }
  if (video_input.total == 0 || video_id == 0xFF) return false;
  if (!parse_video(source, video_input, codec)) return false;
  if (audio_input.total > 0 && audio_id != 0xFF) {
    List<RawSample> araw(allocator_);
    ContainerAudioCodec found = ContainerAudioCodec::Unknown;
    uint32_t rate = 0;
    uint8_t channels = 0;
    int64_t frame_us = 0;
    if (parse_audio(source, audio_input, audio_codec, &araw, &found, &rate, &channels, &frame_us)) {
      if (make_audio_samples(source, audio_input, araw, found, rate, channels)) {
        has_audio_ = true;
        audio_codec_ = found;
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Raw MPEG video elementary stream

bool MpegStreamFile::scan_raw(IByteSource& source) {
  const uint64_t total = source.size();
  if (total < 8) return false;
  uint8_t head[256] = {};
  uint64_t n = total < sizeof(head) ? total : sizeof(head);
  if (source.read(0, ByteView(head, n)) != n) return false;
  hardware::VideoCodec codec = hardware::VideoCodec::Mpeg2;
  bool recognized = false;
  for (uint64_t i = 0; i + 3 < n; ++i) {
    if (head[i] == 0 && head[i + 1] == 0 && head[i + 2] == 1) {
      const uint8_t code = head[i + 3];
      if (code == 0xB3 || code == 0xB8 || code == 0x00) {
        codec = hardware::VideoCodec::Mpeg2;
        recognized = true;
      } else if (code == 0xB0 || code == 0xB6 || code == 0xB5 || (code >= 0x20 && code <= 0x2F)) {
        codec = hardware::VideoCodec::Mpeg4;
        recognized = true;
      } else if ((code & 0x80) == 0) {
        const uint8_t type = code & 0x1F;
        if ((type >= 1 && type <= 9) || (type >= 12 && type <= 23)) {
          codec = hardware::VideoCodec::H264;
          recognized = true;
        }
      }
      break;
    }
  }
  if (!recognized) return false;
  InputStream input(allocator_);
  uint64_t off = 0;
  while (off < total) {
    uint64_t part = total - off;
    if (part > (1ull << 30)) part = 1ull << 30;
    if (!input.append_chunk(off, part)) return false;
    off += part;
  }
  if (!input.points.push_back(Point{0, 0, 0})) return false;
  return parse_video(source, input, codec);
}

}  // namespace media
