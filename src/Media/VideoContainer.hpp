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

// Video containers other than AVI, MP4/MOV, WebM/Matroska and the formats decoded up front: Ogg (Theora),
// MPEG transport and program streams, FLV, IVF and raw MPEG video elementary streams. Each reader lists the
// samples of its first usable video track and (when it has one) its first usable sound track; the bytes stay
// in the source and are read when asked for.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/VideoCodec/VideoTypes.hpp"
#include "Media/ByteSource.hpp"
#include "Media/VideoFiles.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace media {

enum class ContainerAudioCodec : uint8_t { Unknown, Aac, MpegAudio, Opus, Vorbis };

// One packet as stored in a container, and when it is shown.
struct ContainerSample {
  uint64_t offset = 0;
  uint32_t size = 0;
  int64_t pts_us = 0;
  int64_t dts_us = 0;
  bool keyframe = false;
};

// The sound track of a container: its packets with their times, and the decoder configuration they need.
struct ContainerAudioTrack {
  ContainerAudioCodec codec = ContainerAudioCodec::Unknown;
  uint32_t sample_rate = 0;
  uint8_t channels = 0;
  ByteBuffer config;              // AudioSpecificConfig (AAC), identification headers if a decoder needs them
  List<ContainerSample> samples;
  int64_t duration_us = 0;
  explicit ContainerAudioTrack(allocators::IAllocator& allocator) : config(allocator), samples(allocator) {}
};

// What VideoPlayer and the media layer use for the containers above. The source must outlive the reader.
class VideoContainerFile {
 public:
  explicit VideoContainerFile(allocators::IAllocator& allocator) : allocator_(allocator) {}
  ~VideoContainerFile() = default;   // (not virtual: the kernel has no operator delete; UniquePointer destroys the concrete reader)
  VideoContainerFile(const VideoContainerFile&) = delete;
  VideoContainerFile& operator=(const VideoContainerFile&) = delete;

  // Opens and scans the file. False if it is not this format or holds no video track this container can name.
  virtual bool open(IByteSource& source) = 0;
  virtual hardware::VideoCodec video_codec() const = 0;
  virtual uint32_t width() const = 0;
  virtual uint32_t height() const = 0;
  // Decoder configuration (H.264 avcC, AV1 sequence header record, ...): empty when the stream carries it.
  virtual ConstByteView video_config() const = 0;
  // The video packets in decoding order. Each packet is one picture or access unit.
  virtual uint32_t video_sample_count() const = 0;
  virtual const ContainerSample& video_sample(uint32_t index) const = 0;
  virtual bool read_video_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const = 0;
  virtual int64_t duration_us() const = 0;

  // The sound track, if the container has one this OS reads.
  virtual bool has_audio() const { return false; }
  virtual const ContainerAudioTrack* audio() const { return nullptr; }
  virtual bool read_audio_sample(IByteSource& source, uint32_t index, ByteBuffer* out) const {
    (void)source;
    (void)index;
    (void)out;
    return false;
  }

 protected:
  allocators::IAllocator& allocator_;
};

// Opens `format` from `source` (Ogg, MpegTs, MpegPs, Ivf, Flv or MpegVideo); null if it cannot be read or memory ran out.
UniquePointer<VideoContainerFile> open_video_container(IByteSource& source, VideoFileFormat format, allocators::IAllocator& allocator);

}  // namespace media
