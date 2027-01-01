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

// Flash Video (FLV) reader: the header and tags of an FLV file, the packets of its first readable video
// track (H.264/AVC, H.265/HEVC, VP9, AV1, and standard H.263 when the file says codec id 8) and of its
// first readable sound track (AAC, MP3/MPEG audio). Legacy Sorenson Spark (codec id 2), VP6 and the
// screen codecs have no decoder in this OS, so a file with only those has no video track.
#pragma once
#include "Media/VideoContainer.hpp"

namespace media {

class FlvFile final : public VideoContainerFile {
 public:
  explicit FlvFile(allocators::IAllocator& allocator) : VideoContainerFile(allocator), video_samples(allocator), video_config_(allocator) {}
  ~FlvFile() override = default;
  FlvFile(const FlvFile&) = delete;
  FlvFile& operator=(const FlvFile&) = delete;

  bool open(IByteSource& source) override;
  hardware::VideoCodec video_codec() const override { return codec_; }
  uint32_t width() const override { return width_; }
  uint32_t height() const override { return height_; }
  ConstByteView video_config() const override { return video_config_.view(); }
  uint32_t video_sample_count() const override { return static_cast<uint32_t>(video_samples.count()); }
  const ContainerSample& video_sample(uint32_t index) const override { return video_samples[index]; }
  bool read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const override;
  int64_t duration_us() const override { return duration_us_; }

  bool has_audio() const override { return audio_ && audio_->samples.count() > 0 && audio_->codec != ContainerAudioCodec::Unknown; }
  const ContainerAudioTrack* audio() const override { return has_audio() ? audio_.get() : nullptr; }
  bool read_audio_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const override;

 private:
  void clear();

  hardware::VideoCodec codec_ = hardware::VideoCodec::H264;
  uint32_t width_ = 0, height_ = 0;
  int64_t duration_us_ = 0;
  uint32_t metadata_width_ = 0, metadata_height_ = 0;
  int64_t metadata_duration_us_ = 0;
  uint32_t frame_duration_us_ = 0;
  List<ContainerSample> video_samples;
  ByteBuffer video_config_;
  UniquePointer<ContainerAudioTrack> audio_;
};

}  // namespace media
