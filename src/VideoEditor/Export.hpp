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

// Writes a video editor project out as a file (docs/VideoEditor.md):
//   Mp4  H.264 video (through the machine's video encoders: a hardware engine when there is one, the CPU otherwise) and AAC sound,
//        in an MP4 file that every player and web browser reads.
//   Wav  only the sound, 16-bit stereo PCM at the project's sample rate.
// The exporter works on its own copy of the project, a frame at a time (step()), so it can run on a thread of its own while the
// project is edited, and be stopped between frames.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/VideoCodec/IVideoEncoder.hpp"
#include "Media/Audio/AacInternal.hpp"
#include "Media/ByteSink.hpp"
#include "Media/Mp4Writer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"
#include "VideoEditor/Project.hpp"
#include "VideoEditor/Render.hpp"

namespace videoedit {

enum class ExportFormat : uint8_t { Mp4, Wav };
enum class ExportStatus : uint8_t {
  Ok,
  Empty,          // nothing to export: the range has no frames
  NoEncoder,      // the machine has no H.264 encoder (or none for this size), or no AAC for this sample rate
  OutOfMemory,
  WriteFailed,    // the file could not be written (the disk is full)
  TooLong,        // a WAV file over 4 GiB
  BadSettings,
};
const char* export_status_text(ExportStatus status);

struct ExportSettings {
  ExportFormat format = ExportFormat::Mp4;
  uint32_t quality = 70;               // 1 .. 100 (the video's)
  uint32_t audio_bitrate = 192000;     // bits a second of the AAC sound
  int64_t first = 0, end = 0;          // the frames [first, end); end 0: to the end of the project
  bool sound = true;                   // MP4: with a sound track
};

class Exporter {
 public:
  Exporter(allocators::IAllocator& allocator, const MediaServices& services, media::IByteSink& sink);
  ~Exporter();
  Exporter(const Exporter&) = delete;
  Exporter& operator=(const Exporter&) = delete;

  // Copies the project and starts the file.
  [[nodiscard]] ExportStatus begin(const Project& project, const ExportSettings& settings);
  // Writes the next frame (and its sound); after the last one, finishes the file. Ok until done() or a failure.
  [[nodiscard]] ExportStatus step();
  bool done() const { return done_; }
  int64_t frames_done() const { return at_ - first_; }
  int64_t frame_count() const { return end_ - first_; }
  // Media that could not be read in the frames so far (they were left out).
  uint32_t missing() const { return missing_; }

 private:
  [[nodiscard]] ExportStatus video_packets();
  [[nodiscard]] ExportStatus sound_for(int64_t frame);
  [[nodiscard]] ExportStatus encode_sound(bool final);
  [[nodiscard]] ExportStatus start_file(ConstByteView sps, ConstByteView pps);
  [[nodiscard]] ExportStatus finish();

  allocators::IAllocator& allocator_;
  media::IByteSink& sink_;
  Project project_;
  Renderer renderer_;
  ExportSettings settings_;
  List<uint32_t> canvas_;
  UniquePointer<hardware::IVideoEncoder> encoder_;
  media::AacEncoder aac_;
  media::Mp4Writer writer_;
  uint32_t video_track_ = media::Mp4Writer::kNoTrack, audio_track_ = media::Mp4Writer::kNoTrack;
  ByteBuffer sample_, sps_, pps_, asc_;
  ByteBuffer held_;                 // AAC blocks made before the file was started (their sizes in held_sizes_)
  List<uint32_t> held_sizes_;
  List<int16_t> pcm_;               // sound not yet encoded (MP4) / rendered for one frame (WAV)
  ByteBuffer wav_;                  // (scratch for a WAV frame)
  uint64_t wav_bytes_ = 0;
  int64_t first_ = 0, end_ = 0, at_ = 0;
  uint32_t missing_ = 0;
  bool started_ = false, done_ = false, failed_ = false;
};

}  // namespace videoedit
