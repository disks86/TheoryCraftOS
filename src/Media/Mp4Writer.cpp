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

#include "Media/Mp4Writer.hpp"

#include "Utility/StringView.hpp"

namespace media {

namespace {

// Box writing into a buffer, big-endian, remembering whether anything failed (memory ran out) so that a long run of writes is
// checked once.
struct Out {
  explicit Out(ByteBuffer& buffer) : b(buffer) {}
  ByteBuffer& b;
  bool ok = true;

  void u8(uint32_t v) { ok = ok && b.put8(static_cast<uint8_t>(v)); }
  void u16(uint32_t v) {
    const uint8_t x[2] = {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    ok = ok && b.append(ConstByteView(x, 2));
  }
  void u32(uint32_t v) {
    const uint8_t x[4] = {static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    ok = ok && b.append(ConstByteView(x, 4));
  }
  void u64(uint64_t v) {
    u32(static_cast<uint32_t>(v >> 32));
    u32(static_cast<uint32_t>(v));
  }
  void tag(const char* t) { ok = ok && b.put_tag(t); }
  void zeros(uint64_t n) { ok = ok && b.put_zeros(n); }
  void bytes(ConstByteView v) { ok = ok && b.append(v); }
  uint64_t open(const char* type) {
    const uint64_t at = b.size();
    u32(0);
    tag(type);
    return at;
  }
  uint64_t open_full(const char* type, uint32_t version, uint32_t flags) {
    const uint64_t at = open(type);
    u32(version << 24 | (flags & 0xFFFFFF));
    return at;
  }
  // Writes the box's size now that its end is known.
  void close(uint64_t at) {
    if (!ok) return;
    const uint64_t size = b.size() - at;
    if (size > UINT32_MAX) [[unlikely]] {
      ok = false;
      return;
    }
    ByteView all = b.writable_view();
    for (uint32_t i = 0; i < 4; ++i) all[at + i] = static_cast<uint8_t>(size >> (24 - 8 * i));
  }
  // The identity matrix of tkhd and mvhd.
  void matrix() {
    static constexpr uint32_t kMatrix[9] = {0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000};
    for (uint32_t v : kMatrix) u32(v);
  }
};

// The first byte after the next start code (00 00 01) at or after `from`, and where that code begins (both data.size() if there is
// none).
uint64_t next_start(ConstByteView data, uint64_t from, uint64_t* code_at) {
  const uint64_t n = data.size();
  for (uint64_t i = from; n >= 3 && i < n - 2; ++i) {
    if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
      *code_at = i;
      return i + 3;
    }
  }
  *code_at = n;
  return n;
}

// Exp-Golomb reading of an SPS (with the emulation prevention bytes taken out as it goes), for the fields avcC repeats.
class SpsBits {
 public:
  explicit SpsBits(ConstByteView nal) : d_(nal) {}
  bool bit(uint32_t* out) {
    if (bit_ == 0) {
      if (!next_byte()) [[unlikely]] return false;
    }
    --bit_;
    *out = (cur_ >> bit_) & 1;
    return true;
  }
  bool bits(uint32_t count, uint32_t* out) {
    uint32_t v = 0, b = 0;
    for (uint32_t i = 0; i < count; ++i) {
      if (!bit(&b)) [[unlikely]] return false;
      v = v << 1 | b;
    }
    *out = v;
    return true;
  }
  bool ue(uint32_t* out) {
    uint32_t zeros = 0, b = 0;
    for (;;) {
      if (!bit(&b)) [[unlikely]] return false;
      if (b) break;
      if (++zeros > 31) [[unlikely]] return false;
    }
    uint32_t rest = 0;
    if (!bits(zeros, &rest)) [[unlikely]] return false;
    *out = static_cast<uint32_t>((uint64_t{1} << zeros) - 1 + rest);
    return true;
  }

 private:
  bool next_byte() {
    if (at_ >= d_.size()) return false;
    // 00 00 03: the 03 is not part of the data.
    if (zeros_ >= 2 && d_[at_] == 3) {
      zeros_ = 0;
      if (++at_ >= d_.size()) return false;
    }
    cur_ = d_[at_++];
    zeros_ = cur_ == 0 ? zeros_ + 1 : 0;
    bit_ = 8;
    return true;
  }
  ConstByteView d_;
  uint64_t at_ = 0;
  uint32_t cur_ = 0, bit_ = 0, zeros_ = 0;
};

}  // namespace

bool annexb_to_avcc(ConstByteView annexb, ByteBuffer* out, ByteBuffer* sps, ByteBuffer* pps) {
  uint64_t code_at = 0;
  uint64_t pos = next_start(annexb, 0, &code_at);
  uint32_t units = 0;
  while (pos < annexb.size()) {
    uint64_t next_code = 0;
    const uint64_t next = next_start(annexb, pos, &next_code);
    uint64_t end = next_code;
    while (end > pos && annexb[end - 1] == 0) --end;   // (trailing_zero_8bits belong to no NAL unit)
    if (end > pos) {
      const ConstByteView nal = annexb.subview(pos, end - pos);
      const uint32_t type = nal[0] & 0x1F;
      ++units;
      if (type == 7 || type == 8) {
        ByteBuffer* keep = type == 7 ? sps : pps;
        if (keep) {
          keep->clear();
          if (!keep->append(nal)) [[unlikely]] return false;
        }
      } else if (type != 9) {
        if (nal.size() > UINT32_MAX) [[unlikely]] return false;
        const uint32_t n = static_cast<uint32_t>(nal.size());
        const uint8_t length[4] = {static_cast<uint8_t>(n >> 24), static_cast<uint8_t>(n >> 16), static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
        if (!out->append(ConstByteView(length, 4)) || !out->append(nal)) [[unlikely]] return false;
      }
    }
    pos = next;
  }
  return units != 0;
}

bool make_avcc(ConstByteView sps, ConstByteView pps, ByteBuffer* out) {
  if (sps.size() < 4 || pps.empty() || sps.size() > 0xFFFF || pps.size() > 0xFFFF) [[unlikely]] return false;
  const uint32_t profile = sps[1];
  Out o(*out);
  o.u8(1);         // configurationVersion
  o.u8(profile);   // AVCProfileIndication
  o.u8(sps[2]);    // profile_compatibility
  o.u8(sps[3]);    // AVCLevelIndication
  o.u8(0xFF);      // reserved, lengthSizeMinusOne = 3
  o.u8(0xE1);      // reserved, numOfSequenceParameterSets = 1
  o.u16(static_cast<uint32_t>(sps.size()));
  o.bytes(sps);
  o.u8(1);
  o.u16(static_cast<uint32_t>(pps.size()));
  o.bytes(pps);
  // The High profiles add the chroma format and the bit depths, read from the SPS itself.
  if (profile == 100 || profile == 110 || profile == 122 || profile == 144) {
    SpsBits bits(sps.subview(4));
    uint32_t id = 0, chroma = 0, separate = 0, luma = 0, chroma_depth = 0;
    if (!bits.ue(&id) || !bits.ue(&chroma) || chroma > 3) [[unlikely]] return false;
    if (chroma == 3 && !bits.bit(&separate)) [[unlikely]] return false;
    if (!bits.ue(&luma) || !bits.ue(&chroma_depth) || luma > 6 || chroma_depth > 6) [[unlikely]] return false;
    o.u8(0xFC | chroma);
    o.u8(0xF8 | luma);
    o.u8(0xF8 | chroma_depth);
    o.u8(0);   // numOfSequenceParameterSetExt
  }
  return o.ok;
}

Mp4Writer::Mp4Writer(IByteSink& sink, allocators::IAllocator& allocator) : sink_(sink), allocator_(allocator), video_(allocator), audio_(allocator) {}

uint32_t Mp4Writer::add_video_track(uint32_t width, uint32_t height, uint32_t fps_numerator, uint32_t fps_denominator, ConstByteView avcc) {
  if (begun_ || count_ >= kMaxTracks || video_.timescale != 0) [[unlikely]] return kNoTrack;
  if (width == 0 || height == 0 || width > 0xFFFF || height > 0xFFFF || fps_numerator == 0 || fps_denominator == 0 || avcc.empty()) [[unlikely]] return kNoTrack;
  if (fps_numerator > 1000000 || fps_denominator > 1000000) [[unlikely]] return kNoTrack;
  const uint32_t times = fps_numerator >= 1000 ? 1 : (1000 + fps_numerator - 1) / fps_numerator;
  video_.kind = Kind::Video;
  video_.width = width;
  video_.height = height;
  video_.timescale = fps_numerator * times;
  video_.sample_delta = fps_denominator * times;
  if (!video_.config.append(avcc)) [[unlikely]] {
    video_.timescale = 0;
    return kNoTrack;
  }
  tracks_[count_] = &video_;
  return count_++;
}

uint32_t Mp4Writer::add_audio_track(uint32_t sample_rate, uint32_t channels, ConstByteView audio_config, uint32_t average_bitrate, uint32_t priming_frames) {
  if (begun_ || count_ >= kMaxTracks || audio_.timescale != 0) [[unlikely]] return kNoTrack;
  if (sample_rate == 0 || sample_rate > 0xFFFF || channels == 0 || channels > 8 || audio_config.empty() || audio_config.size() > 100) [[unlikely]] return kNoTrack;
  audio_.kind = Kind::Audio;
  audio_.sample_rate = sample_rate;
  audio_.channels = channels;
  audio_.bitrate = average_bitrate;
  audio_.timescale = sample_rate;
  audio_.sample_delta = 1024;
  audio_.skip = priming_frames;
  if (!audio_.config.append(audio_config)) [[unlikely]] {
    audio_.timescale = 0;
    return kNoTrack;
  }
  tracks_[count_] = &audio_;
  return count_++;
}

bool Mp4Writer::begin() {
  if (begun_ || count_ == 0) [[unlikely]] return false;
  ByteBuffer head(allocator_);
  Out o(head);
  const uint64_t ftyp = o.open("ftyp");
  o.tag("isom");
  o.u32(0x200);
  o.tag("isom");
  o.tag("iso2");
  if (video_.timescale) o.tag("avc1");
  o.tag("mp41");
  o.close(ftyp);
  mdat_at_ = head.size();
  o.u32(1);          // the size is in the 64 bits after the type
  o.tag("mdat");
  o.u64(0);          // (written by finish())
  if (!o.ok || !sink_.write(0, head.view())) [[unlikely]] {
    failed_ = true;
    return false;
  }
  at_ = head.size();
  begun_ = true;
  return true;
}

bool Mp4Writer::add_sample(uint32_t track, ConstByteView data, bool sync) {
  if (!begun_ || finished_ || failed_ || track >= count_ || data.size() > UINT32_MAX) [[unlikely]] return false;
  Track& t = *tracks_[track];
  const uint32_t size = static_cast<uint32_t>(data.size());
  if (!t.sizes.push_back(size) || !t.offsets.push_back(at_)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  if (sync && t.kind == Kind::Video && !t.syncs.push_back(static_cast<uint32_t>(t.sizes.count()))) [[unlikely]] {
    failed_ = true;
    return false;
  }
  if (!sink_.write(at_, data)) [[unlikely]] {
    failed_ = true;
    return false;
  }
  at_ += size;
  t.max_sample = size > t.max_sample ? size : t.max_sample;
  return true;
}

uint64_t Mp4Writer::movie_duration(const Track& track) const {
  const uint64_t units = track.sizes.count() * uint64_t{track.sample_delta};
  const uint64_t played = units > track.skip ? units - track.skip : 0;
  return track.timescale ? played * 1000 / track.timescale : 0;
}

bool Mp4Writer::write_trak(ByteBuffer* out, const Track& t, uint32_t id) const {
  Out o(*out);
  const bool video = t.kind == Kind::Video;
  const uint64_t duration = movie_duration(t);
  const uint64_t media_duration = t.sizes.count() * uint64_t{t.sample_delta};
  const uint64_t trak = o.open("trak");
  const uint64_t tkhd = o.open_full("tkhd", 1, 3);   // (enabled, in the movie)
  o.u64(0);
  o.u64(0);
  o.u32(id);
  o.u32(0);
  o.u64(duration);
  o.zeros(8);
  o.u16(0);                       // layer
  o.u16(video ? 0 : 1);           // alternate_group
  o.u16(video ? 0 : 0x0100);      // volume
  o.u16(0);
  o.matrix();
  o.u32(video ? t.width << 16 : 0);
  o.u32(video ? t.height << 16 : 0);
  o.close(tkhd);
  if (t.skip) {   // the leading frames the encoder had to put there are not played
    const uint64_t edts = o.open("edts");
    const uint64_t elst = o.open_full("elst", 1, 0);
    o.u32(1);
    o.u64(duration);
    o.u64(t.skip);
    o.u32(0x00010000);
    o.close(elst);
    o.close(edts);
  }
  const uint64_t mdia = o.open("mdia");
  const uint64_t mdhd = o.open_full("mdhd", 1, 0);
  o.u64(0);
  o.u64(0);
  o.u32(t.timescale);
  o.u64(media_duration);
  o.u16(0x55C4);   // "und"
  o.u16(0);
  o.close(mdhd);
  const uint64_t hdlr = o.open_full("hdlr", 0, 0);
  o.u32(0);
  o.tag(video ? "vide" : "soun");
  o.zeros(12);
  const char* name = video ? "VideoHandler" : "SoundHandler";
  o.bytes(StringView(name).bytes());
  o.u8(0);
  o.close(hdlr);
  const uint64_t minf = o.open("minf");
  if (video) {
    const uint64_t vmhd = o.open_full("vmhd", 0, 1);
    o.zeros(8);
    o.close(vmhd);
  } else {
    const uint64_t smhd = o.open_full("smhd", 0, 0);
    o.zeros(4);
    o.close(smhd);
  }
  const uint64_t dinf = o.open("dinf");
  const uint64_t dref = o.open_full("dref", 0, 0);
  o.u32(1);
  const uint64_t url = o.open_full("url ", 0, 1);   // (the data is in this file)
  o.close(url);
  o.close(dref);
  o.close(dinf);
  const uint64_t stbl = o.open("stbl");
  const uint64_t stsd = o.open_full("stsd", 0, 0);
  o.u32(1);
  if (video) {
    const uint64_t avc1 = o.open("avc1");
    o.zeros(6);
    o.u16(1);                 // data_reference_index
    o.zeros(16);
    o.u16(t.width);
    o.u16(t.height);
    o.u32(0x00480000);        // 72 dpi
    o.u32(0x00480000);
    o.u32(0);
    o.u16(1);                 // frame_count
    o.zeros(32);              // compressorname
    o.u16(0x0018);            // depth
    o.u16(0xFFFF);            // pre_defined = -1
    const uint64_t avcc = o.open("avcC");
    o.bytes(t.config.view());
    o.close(avcc);
    o.close(avc1);
  } else {
    const uint64_t mp4a = o.open("mp4a");
    o.zeros(6);
    o.u16(1);
    o.zeros(8);
    o.u16(t.channels);
    o.u16(16);
    o.u32(0);
    o.u32(t.sample_rate << 16);
    const uint64_t esds = o.open_full("esds", 0, 0);
    const uint32_t asc = static_cast<uint32_t>(t.config.size());
    o.u8(0x03);               // ES_Descriptor
    o.u8(3 + 2 + 13 + 2 + asc + 3);
    o.u16(0);                 // ES_ID
    o.u8(0);                  // no dependence, URL or OCR stream
    o.u8(0x04);               // DecoderConfigDescriptor
    o.u8(13 + 2 + asc);
    o.u8(0x40);               // Audio ISO/IEC 14496-3
    o.u8(0x15);               // AudioStream, upStream 0, reserved 1
    o.u8(t.max_sample >> 16);
    o.u16(t.max_sample & 0xFFFF);
    o.u32(t.bitrate);         // maxBitrate (the encoder's average is all that is known)
    o.u32(t.bitrate);
    o.u8(0x05);               // DecoderSpecificInfo
    o.u8(asc);
    o.bytes(t.config.view());
    o.u8(0x06);               // SLConfigDescriptor
    o.u8(1);
    o.u8(2);                  // predefined: MP4
    o.close(esds);
    o.close(mp4a);
  }
  o.close(stsd);
  const uint32_t samples = static_cast<uint32_t>(t.sizes.count());
  const uint64_t stts = o.open_full("stts", 0, 0);
  o.u32(samples ? 1 : 0);
  if (samples) {
    o.u32(samples);
    o.u32(t.sample_delta);
  }
  o.close(stts);
  if (video && t.syncs.count() != samples) {   // (no stss: every sample is a sync sample)
    const uint64_t stss = o.open_full("stss", 0, 0);
    o.u32(static_cast<uint32_t>(t.syncs.count()));
    for (const uint32_t n : t.syncs) o.u32(n);
    o.close(stss);
  }
  const uint64_t stsc = o.open_full("stsc", 0, 0);   // one sample in each chunk
  o.u32(samples ? 1 : 0);
  if (samples) {
    o.u32(1);
    o.u32(1);
    o.u32(1);
  }
  o.close(stsc);
  const uint64_t stsz = o.open_full("stsz", 0, 0);
  o.u32(0);
  o.u32(samples);
  for (const uint32_t size : t.sizes) o.u32(size);
  o.close(stsz);
  const uint64_t co64 = o.open_full("co64", 0, 0);
  o.u32(samples);
  for (const uint64_t offset : t.offsets) o.u64(offset);
  o.close(co64);
  o.close(stbl);
  o.close(minf);
  o.close(mdia);
  o.close(trak);
  return o.ok;
}

bool Mp4Writer::write_moov(ByteBuffer* out) const {
  Out o(*out);
  uint64_t duration = 0;
  for (uint32_t i = 0; i < count_; ++i) {
    const uint64_t d = movie_duration(*tracks_[i]);
    duration = d > duration ? d : duration;
  }
  const uint64_t moov = o.open("moov");
  const uint64_t mvhd = o.open_full("mvhd", 1, 0);
  o.u64(0);
  o.u64(0);
  o.u32(1000);
  o.u64(duration);
  o.u32(0x00010000);   // rate 1.0
  o.u16(0x0100);       // volume 1.0
  o.zeros(10);
  o.matrix();
  o.zeros(24);
  o.u32(count_ + 1);   // next_track_ID
  o.close(mvhd);
  if (!o.ok) [[unlikely]] return false;
  for (uint32_t i = 0; i < count_; ++i) {
    if (!write_trak(out, *tracks_[i], i + 1)) [[unlikely]] return false;
  }
  o.close(moov);
  return o.ok;
}

bool Mp4Writer::finish() {
  if (!begun_ || finished_ || failed_) [[unlikely]] return false;
  finished_ = true;
  uint8_t size[8];
  const uint64_t mdat_size = at_ - mdat_at_;
  for (uint32_t i = 0; i < 8; ++i) size[i] = static_cast<uint8_t>(mdat_size >> (56 - 8 * i));
  if (!sink_.write(mdat_at_ + 8, ConstByteView(size, 8))) [[unlikely]] return false;
  ByteBuffer moov(allocator_);
  if (!write_moov(&moov) || !sink_.write(at_, moov.view())) [[unlikely]] return false;
  at_ += moov.size();
  return true;
}

}  // namespace media
