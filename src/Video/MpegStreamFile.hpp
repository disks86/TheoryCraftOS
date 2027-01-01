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

// Readers for MPEG transport streams (188-byte TS, 192-byte M2TS and 204-byte TS with FEC),
// MPEG program streams (MPG/MPEG/VOB) and raw MPEG-1/2, H.264 and MPEG-4 Part 2 video streams.
// Video payloads are listed as access units in decoding order; TS payloads that are scattered over
// packets keep their chunk list and are reassembled by read_video_sample().
#pragma once
#include "Media/VideoContainer.hpp"

namespace media {

class MpegStreamFile final : public VideoContainerFile {
 public:
  explicit MpegStreamFile(allocators::IAllocator& allocator);
  ~MpegStreamFile() override;

  // Detects the kind of stream from the first bytes and opens it.
  bool open(IByteSource& source) override;
  // Opens as the given format (MpegTs, MpegPs or MpegVideo).
  bool open_as(IByteSource& source, VideoFileFormat format);

  hardware::VideoCodec video_codec() const override { return codec_; }
  uint32_t width() const override { return width_; }
  uint32_t height() const override { return height_; }
  ConstByteView video_config() const override { return config_.view(); }
  uint32_t video_sample_count() const override { return static_cast<uint32_t>(video_.count()); }
  const ContainerSample& video_sample(uint32_t index) const override;
  bool read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const override;
  int64_t duration_us() const override { return duration_us_; }

  bool has_audio() const override { return has_audio_; }
  const ContainerAudioTrack* audio() const override { return has_audio_ ? &audio_track_ : nullptr; }
  bool read_audio_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const override;

  struct Chunk {
    uint64_t offset = 0;
    uint32_t size = 0;
  };
  struct Point {
    uint64_t pos = 0;         // stream byte position of the start of a PES payload
    int64_t pts_us = -1;
    int64_t dts_us = -1;
  };
  struct StoredSample {
    ContainerSample info;
    uint32_t chunk_begin = 0;
    uint32_t chunk_count = 0;
  };
  struct InputStream {
    explicit InputStream(allocators::IAllocator& allocator) : chunks(allocator), starts(allocator), points(allocator) {}
    List<Chunk> chunks;
    List<uint64_t> starts;
    List<Point> points;
    uint64_t total = 0;
    bool append_chunk(uint64_t offset, uint64_t size);
  };
  struct RawSample {
    uint64_t start = 0, end = 0;
    bool keyframe = false;
    int64_t pts_us = 0, dts_us = 0;
    uint32_t temporal_ref = 0;
    bool has_temporal = false;
  };

 private:
  void clear();
  bool scan_ts(IByteSource& source);
  bool scan_ps(IByteSource& source);
  bool scan_raw(IByteSource& source);
  bool parse_video(IByteSource& source, const InputStream& input, hardware::VideoCodec codec);
  bool parse_video_mpeg12(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us);
  bool parse_video_mpeg4(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us);
  bool parse_video_h264(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us);
  bool parse_video_hevc(IByteSource& source, const InputStream& input, List<RawSample>* raw, int64_t* frame_us);
  bool parse_audio(IByteSource& source, const InputStream& input, ContainerAudioCodec codec, List<RawSample>* raw, ContainerAudioCodec* found,
                   uint32_t* rate, uint8_t* channels, int64_t* frame_us);
  bool make_video_samples(IByteSource& source, const InputStream& input, List<RawSample>& raw, int64_t default_frame_us);
  bool make_audio_samples(IByteSource& source, const InputStream& input, List<RawSample>& raw, ContainerAudioCodec codec, uint32_t rate, uint8_t channels);
  static bool read_stored(IByteSource& source, const List<Chunk>& chunks, const StoredSample& sample, ByteBuffer* out);
  static int64_t point_time(const InputStream& input, uint64_t start, uint64_t end, int64_t* pts, int64_t* dts, bool allow_previous);

  hardware::VideoCodec codec_ = hardware::VideoCodec::Mpeg2;
  uint32_t width_ = 0, height_ = 0;
  int64_t duration_us_ = 0;
  int64_t time_base_us_ = 0;
  int64_t audio_frame_us_ = 0;
  bool has_audio_ = false;
  ContainerAudioCodec audio_codec_ = ContainerAudioCodec::Unknown;
  ByteBuffer config_;
  List<Chunk> video_chunks_;
  List<StoredSample> video_;
  List<Chunk> audio_chunks_;
  List<StoredSample> audio_;
  ContainerAudioTrack audio_track_;
  ContainerSample empty_sample_;
};

}  // namespace media
