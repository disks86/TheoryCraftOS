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

// The first Theora bitstream of an Ogg file (video only: Ogg Vorbis, Opus and FLAC sound is read by the audio
// layer's own Ogg readers). The three Theora header packets are exposed as decoder configuration, each prefixed
// by its 32-bit little-endian length.
#pragma once
#include "Media/VideoContainer.hpp"

namespace media {

class OggFile final : public VideoContainerFile {
 public:
  explicit OggFile(allocators::IAllocator& allocator);

  bool open(IByteSource& source) override;
  hardware::VideoCodec video_codec() const override { return hardware::VideoCodec::Theora; }
  uint32_t width() const override { return width_; }
  uint32_t height() const override { return height_; }
  ConstByteView video_config() const override { return config_.view(); }
  uint32_t video_sample_count() const override { return static_cast<uint32_t>(packets_.count()); }
  const ContainerSample& video_sample(uint32_t index) const override;
  bool read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const override;
  int64_t duration_us() const override { return duration_us_; }

 private:
  struct Span {
    uint64_t offset = 0;
    uint32_t size = 0;
  };
  struct PacketMeta {
    ContainerSample sample;
    uint32_t span_first = 0;
    uint32_t span_count = 0;
    bool timed = false;
  };

  bool process_packet(IByteSource& source, uint32_t serial);
  bool select_theora(IByteSource& source);
  bool parse_ident(ConstByteView packet);
  bool append_header(ByteBuffer* header, uint64_t size);
  bool read_pending(IByteSource& source, uint64_t max_bytes, ByteBuffer* out) const;
  bool read_prefix(IByteSource& source, uint64_t max_bytes, uint8_t* out, uint64_t* got) const;

  allocators::IAllocator& allocator_;
  ByteBuffer config_;
  List<PacketMeta> packets_;
  List<Span> spans_;
  List<Span> pending_;
  ByteBuffer scratch_;
  uint64_t pending_size_ = 0;
  uint64_t last_frame_ = 0;
  bool have_frame_ = false;
  uint8_t version_major_ = 0, version_minor_ = 0, version_subminor_ = 0;
  uint32_t width_ = 0, height_ = 0;
  uint32_t fps_num_ = 0, fps_den_ = 0;
  uint32_t keyframe_shift_ = 0;
  uint32_t serial_ = 0;
  bool selected_ = false;
  bool in_packet_ = false;
  uint32_t headers_ = 0;
  int64_t duration_us_ = 0;
};

}  // namespace media
