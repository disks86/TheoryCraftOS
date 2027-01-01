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

// The video editor's way to its media files (docs/VideoEditor.md): finding out what a file is when it is added to the bin
// (probe_media), and reading pictures and sound out of it while the timeline is shown or exported (MediaSource, SourcePool).
//
// Video files are read with video::VideoPlayer, which never plays here: it is moved to the time a frame needs and its picture is
// taken - so every format and codec the media player reads (and the hardware decoders it uses) works in the editor too. Sound comes
// from media::open_audio_stream (sound files, and the sound of MP4, MOV, WebM and Matroska files) or from the AVI file's own audio
// stream. Pictures are decoded once and kept.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Audio/PcmSource.hpp"
#include "Graphics/GraphicsTypes.hpp"
#include "Hardware/Clock/IClock.hpp"
#include "Hardware/VideoCodec/SystemVideoCodecs.hpp"
#include "Media/ByteSource.hpp"
#include "Media/Image.hpp"
#include "Media/VideoContainer.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"
#include "Video/AviFile.hpp"
#include "Video/VideoPlayer.hpp"
#include "VideoEditor/Project.hpp"

namespace videoedit {

// Opens the files a project refers to (the file system, or memory in the tests).
class IMediaFiles {
 public:
  // The file at `path`, or null if it cannot be opened.
  virtual UniquePointer<media::IByteSource> open(StringView path) = 0;

 protected:
  constexpr IMediaFiles() = default;
  ~IMediaFiles() = default;
};

// What the editor reads media with. `codecs` and `clock` may be null: video files then cannot be read (pictures and sound can).
struct MediaServices {
  IMediaFiles* files = nullptr;
  hardware::SystemVideoCodecs* codecs = nullptr;
  const hardware::IClock* clock = nullptr;
};

enum class ProbeResult : uint8_t { Ok, NotFound, Unsupported, NoVideoDecoder, TooLarge, OutOfMemory };
const char* probe_result_text(ProbeResult result);

// Pictures are read whole: at most this many bytes.
constexpr uint64_t kMaxPictureFileBytes = 256ull << 20;

// Fills `out` (kind, name from the file's name, path, length, picture size, whether it has a picture and sound) for the file at
// `path`. A one-frame video file without sound (a still picture the player reads) is a Picture.
[[nodiscard]] ProbeResult probe_media(const MediaServices& services, StringView path, allocators::IAllocator& allocator, MediaItem* out);

// One media file opened for reading.
class MediaSource {
 public:
  explicit MediaSource(allocators::IAllocator& allocator);   // (use open())
  ~MediaSource();
  MediaSource(const MediaSource&) = delete;
  MediaSource& operator=(const MediaSource&) = delete;

  static UniquePointer<MediaSource> open(const MediaItem& item, const MediaServices& services, allocators::IAllocator& allocator);

  // The picture at a time of the file (clamped to the file), valid until the next call. False if the file has no picture or it
  // could not be decoded.
  bool picture(int64_t time_us, graphics::Surface* out);
  // Sound: the file's own rate, read as stereo.
  bool has_sound() const { return sound_ != nullptr; }
  uint32_t sample_rate() const { return rate_; }
  uint64_t sample_frames() const;
  // Reads stereo frames from `frame` into `out` (2 samples a frame); returns the frames read (fewer at the end).
  uint32_t read_sound(uint64_t frame, ArrayView<int16_t> out);

 private:
  allocators::IAllocator& allocator_;
  UniquePointer<media::IByteSource> file_;     // (first: what is below reads from it, and goes before it)
  UniquePointer<media::IByteSource> sound_file_;
  UniquePointer<video::VideoPlayer> player_;
  UniquePointer<video::AviFile> avi_;          // an AVI file's sound
  UniquePointer<media::VideoContainerFile> sound_container_;   // the container reader its sound comes from
  UniquePointer<audio::IPcmSource> sound_;
  media::Image still_;
  ByteBuffer raw_;                              // a read of the sound in the file's own layout
  uint32_t rate_ = 0;
  uint8_t channels_ = 0, bytes_ = 2;
  int64_t shown_us_ = -1;
};

// The open media of a project, by id: opened when first used, closed when they have not been used for a while (only kMaxOpen
// stay open). One pool belongs to one thread.
class SourcePool {
 public:
  static constexpr uint32_t kMaxOpen = 24;

  SourcePool(allocators::IAllocator& allocator, const MediaServices& services) : allocator_(allocator), services_(services), entries_(allocator) {}

  // The source of a media item, or null if it cannot be opened (then that is not tried again until forget()). An item is known by its
  // id and its file: the same id with another path (another project's item) is opened afresh.
  MediaSource* get(const MediaItem& item);
  // The file of an item may have changed (or the item is gone): it is opened afresh next time.
  void forget(uint32_t id);
  void clear() { entries_.clear(); }
  const MediaServices& services() const { return services_; }

 private:
  struct Entry {
    explicit Entry(allocators::IAllocator& allocator) : path(allocator) {}
    uint32_t id = 0;
    String path;
    uint64_t used = 0;
    bool failed = false;
    UniquePointer<MediaSource> source;
  };
  allocators::IAllocator& allocator_;
  MediaServices services_;
  List<UniquePointer<Entry>> entries_;
  uint64_t clock_ = 0;
};

}  // namespace videoedit
