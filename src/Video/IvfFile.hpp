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

// IVF: the simple frame container the VP8, VP9 and AV1 codecs are tested in (DKIF header, then for each frame a
// 4-byte little-endian size, an 8-byte little-endian timestamp and the frame's bytes).
#pragma once
#include "Media/VideoContainer.hpp"

namespace media {

class IvfFile final : public VideoContainerFile {
 public:
  explicit IvfFile(allocators::IAllocator& allocator) : VideoContainerFile(allocator), samples_(allocator) {}
  ~IvfFile() override = default;
  IvfFile(const IvfFile&) = delete;
  IvfFile& operator=(const IvfFile&) = delete;

  bool open(IByteSource& source) override;
  hardware::VideoCodec video_codec() const override { return codec_; }
  uint32_t width() const override { return width_; }
  uint32_t height() const override { return height_; }
  ConstByteView video_config() const override { return ConstByteView(); }
  uint32_t video_sample_count() const override { return static_cast<uint32_t>(samples_.count()); }
  const ContainerSample& video_sample(uint32_t index) const override { return samples_[index]; }
  bool read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const override;
  int64_t duration_us() const override { return duration_us_; }

 private:
  hardware::VideoCodec codec_ = hardware::VideoCodec::Vp8;
  uint32_t width_ = 0, height_ = 0;
  List<ContainerSample> samples_;
  int64_t duration_us_ = 0;
};

}  // namespace media
