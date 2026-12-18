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

// Writes an MP4 file (ISO/IEC 14496-12 and -14): an H.264 video track ('avc1' with its avcC record, ISO/IEC 14496-15) and an AAC
// audio track ('mp4a' with an esds descriptor), or either alone. The samples go to the sink as they are added, inside one 'mdat' box
// (with a 64-bit size, so files over 4 GiB work); the tables that say where they are ('moov') are kept in memory and written after
// them by finish(). Add the samples of the two tracks in the order they are to be read (by time, interleaved): a player then reads the
// file front to back.
//
// The video samples are H.264 access units in the MP4 form (each NAL unit behind a four-byte length). annexb_to_avcc() turns the
// start-code form an encoder produces into that, and collects the parameter sets for make_avcc().
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Media/ByteSink.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

// Converts one Annex B access unit (NAL units behind 00 00 01 / 00 00 00 01 start codes) into length-prefixed NAL units appended
// to `out`. Sequence and picture parameter sets (types 7 and 8) are not copied into `out` but replace what `sps` / `pps` hold (when
// they are not null); access unit delimiters (type 9) are dropped. False if the data holds no NAL unit or memory ran out.
[[nodiscard]] bool annexb_to_avcc(ConstByteView annexb, ByteBuffer* out, ByteBuffer* sps, ByteBuffer* pps);
// The AVCDecoderConfigurationRecord for one SPS and one PPS (NAL units without start codes), with four-byte lengths. False if the SPS
// is shorter than its four header bytes, either is empty or longer than 65535 bytes, or memory ran out.
[[nodiscard]] bool make_avcc(ConstByteView sps, ConstByteView pps, ByteBuffer* out);

class Mp4Writer {
 public:
  static constexpr uint32_t kNoTrack = UINT32_MAX;
  static constexpr uint32_t kMaxTracks = 2;

  Mp4Writer(IByteSink& sink, allocators::IAllocator& allocator);
  Mp4Writer(const Mp4Writer&) = delete;
  Mp4Writer& operator=(const Mp4Writer&) = delete;

  // The tracks, before begin(). `avcc` and `audio_config` are copied. The video's time scale is the frame rate's numerator (times a
  // whole number that brings it to at least 1000), so that each frame lasts a whole number of units. Return the track's number, or
  // kNoTrack if the arguments are out of range, there are two tracks already, or memory ran out.
  uint32_t add_video_track(uint32_t width, uint32_t height, uint32_t fps_numerator, uint32_t fps_denominator, ConstByteView avcc);
  // AAC: `audio_config` is the AudioSpecificConfig; every sample is one raw_data_block of 1024 frames. `priming_frames` of the start
  // are the encoder's delay: an edit list tells players to drop them.
  uint32_t add_audio_track(uint32_t sample_rate, uint32_t channels, ConstByteView audio_config, uint32_t average_bitrate, uint32_t priming_frames);

  // Writes the file's header ('ftyp') and opens the 'mdat' box. False if there is no track or the sink failed.
  [[nodiscard]] bool begin();
  // One sample of a track: video, one access unit lasting one frame (in MP4 form; `sync` for an IDR picture); audio, one AAC block
  // lasting 1024 frames. False if the track does not exist, begin() was not called, the sink failed or memory ran out.
  [[nodiscard]] bool add_sample(uint32_t track, ConstByteView data, bool sync);
  // Closes 'mdat' and writes 'moov' after it. After this the file is whole; nothing more can be added.
  [[nodiscard]] bool finish();

  uint64_t bytes_written() const { return at_; }
  uint32_t sample_count(uint32_t track) const { return track < count_ ? static_cast<uint32_t>(tracks_[track]->sizes.count()) : 0; }

 private:
  enum class Kind : uint8_t { Video, Audio };
  struct Track {
    explicit Track(allocators::IAllocator& allocator) : config(allocator), sizes(allocator), offsets(allocator), syncs(allocator) {}
    Kind kind = Kind::Video;
    uint32_t width = 0, height = 0;          // video
    uint32_t sample_rate = 0, channels = 0;  // audio
    uint32_t bitrate = 0, max_sample = 0;
    uint32_t timescale = 0, sample_delta = 0;   // every sample lasts sample_delta units
    uint32_t skip = 0;                       // leading units to drop
    ByteBuffer config;                       // avcC record / AudioSpecificConfig
    List<uint32_t> sizes;
    List<uint64_t> offsets;
    List<uint32_t> syncs;                    // 1-based numbers of the sync samples (video)
  };

  [[nodiscard]] bool write_moov(ByteBuffer* out) const;
  [[nodiscard]] bool write_trak(ByteBuffer* out, const Track& track, uint32_t id) const;
  uint64_t movie_duration(const Track& track) const;   // in the movie's time scale (milliseconds)

  IByteSink& sink_;
  allocators::IAllocator& allocator_;
  Track video_, audio_;
  Track* tracks_[kMaxTracks] = {};
  uint32_t count_ = 0;
  uint64_t mdat_at_ = 0;   // where the 'mdat' header is
  uint64_t at_ = 0;        // where the next byte goes
  bool begun_ = false, finished_ = false, failed_ = false;
};

}  // namespace media
