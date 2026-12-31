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

// The audio editor's document (docs/AudioEditor.md): the whole sound in memory as 16-bit signed samples (mono or stereo), its sample
// rate, the selected range of frames, the clipboard, and every edit, checked and undoable. It also reads every sound format the media
// decoders know (WAV, AIFF, AU, FLAC, Ogg FLAC, Ogg Vorbis, Ogg Opus, MP3, AAC, M4A/MP4, WebM, WavPack, TTA, QOA, CAF,
// ALAC and Ogg Speex) and the editor's own .tcaudio project, and writes .tcaudio and every format the encoders have.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Media/AudioCodecs.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace audioedit {

enum class Status : uint8_t {
  Ok,
  OutOfMemory,
  Empty,          // nothing to work on
  NoSelection,    // the command needs a selected range
  OutOfRange,     // a range beyond the sound
  Unsupported,    // a format or file the editor cannot read
  DecodeFailed,   // the file is damaged or not sound
  FileTooLarge,
  NoEncoder,      // the format has no encoder (decoding only)
  BadSettings,
};

const char* status_text(Status status);

// The formats the editor can write. Opening works for every format media::decode_audio knows.
enum class Format : uint8_t { Wav, Aiff, Au, Flac, Aac, Mp3, Vorbis, Opus, WavPack, Tta, Qoa, Caf, Alac, OggFlac, Speex, kCount };

struct FormatInfo {
  Format format;
  media::AudioFileFormat file_format;
  const char* name;
  const char* extension;
  bool lossy;
};
const FormatInfo& format_info(Format format);
// The export format for a file name (by its extension), or false if the name is not one of the exportable kinds.
bool format_for_name(StringView path, Format* out);

// Names the editor opens: its own project and every common sound file.
bool is_audio_name(StringView path);
inline bool is_project_name(StringView path) { return path.size() > 8 && path.last(8).equals_ignore_case(".tcaudio"); }

// A piece of sound copied from a document (owns its samples through the document's allocator).
struct Clipboard {
  allocators::IAllocator* allocator = nullptr;
  ArrayView<int16_t> samples;
  uint64_t frames = 0;
  uint32_t channels = 0, sample_rate = 0;
  Clipboard() = default;
  Clipboard(const Clipboard&) = delete;
  Clipboard& operator=(const Clipboard&) = delete;
  ~Clipboard() {
    if (allocator) release_view(*allocator, samples);
  }
  void clear() {
    if (allocator) release_view(*allocator, samples);
    samples = ArrayView<int16_t>();
    frames = channels = sample_rate = 0;
  }
  uint64_t bytes() const { return samples.size() * sizeof(int16_t); }
};

class Document {
 public:
  static constexpr uint32_t kMaxUndo = 32;
  static constexpr uint64_t kMaxFrames = uint64_t{1} << 29;      // about 3 hours at 48 kHz
  static constexpr uint64_t kMaxSamples = uint64_t{1} << 30;

  explicit Document(allocators::IAllocator& allocator);
  ~Document();
  Document(const Document&) = delete;
  Document& operator=(const Document&) = delete;

  // --- Reading and writing
  // Replaces the document with the sound in `data`: a .tcaudio project or any sound file the decoders read. Checks every size.
  [[nodiscard]] Status load(ConstByteView data);
  // Loads a .tcaudio project from `data` (Header + 16-bit samples); BadSettings if it is not a valid project.
  [[nodiscard]] Status load_project(ConstByteView data);
  // Writes the whole sound as a .tcaudio project (or the selected range when `selection_only`).
  [[nodiscard]] Status save_project(ByteBuffer* out, bool selection_only = false) const;
  // Encodes the whole sound (or the selected range) in an exportable format. AAC uses `aac_bitrate` (0: a default).
  [[nodiscard]] Status encode(Format format, ByteBuffer* out, bool selection_only = false, uint32_t aac_bitrate = 0) const;

  // --- What the sound is
  uint32_t channels() const { return channels_; }
  uint32_t sample_rate() const { return sample_rate_; }
  uint64_t frames() const { return frames_; }
  bool empty() const { return frames_ == 0; }
  ArrayView<const int16_t> samples() const { return ArrayView<const int16_t>(samples_.data(), samples_.size()); }
  // The samples as bytes for an audio source (contiguous 16-bit little-endian samples: the byte view is safe for that ABI boundary).
  ConstByteView bytes() const {
    return ConstByteView(reinterpret_cast<const uint8_t*>(samples_.data()), samples_.size() * sizeof(int16_t));
  }
  media::AudioFileFormat source_format() const { return source_format_; }
  // A newly created empty document with the given format (for File > New).
  [[nodiscard]] Status create(uint32_t sample_rate, uint32_t channels, uint64_t frames);
  void reset_empty(uint32_t sample_rate = 48000, uint32_t channels = 2);

  // --- Selection (in frames). The selection is always [start, end), start <= end <= frames.
  uint64_t selection_start() const { return sel_start_; }
  uint64_t selection_end() const { return sel_end_; }
  bool has_selection() const { return sel_end_ > sel_start_; }
  uint64_t selection_frames() const { return sel_end_ - sel_start_; }
  void set_selection(uint64_t start, uint64_t end);
  void select_all() { set_selection(0, frames_); }
  void select_none() { sel_end_ = sel_start_; }
  // The range an edit works on: the selection, or the whole sound when nothing is selected. False if the sound is empty.
  bool edit_range(uint64_t* start, uint64_t* end) const;

  // --- Editing. Each makes a snapshot first and leaves the document as it was when it fails. The selection follows the change.
  [[nodiscard]] Status delete_selection();
  [[nodiscard]] Status copy(Clipboard* out) const;
  [[nodiscard]] Status cut(Clipboard* out);
  [[nodiscard]] Status paste(const Clipboard& clip);   // replaces the selection, or inserts at its start when there is none
  [[nodiscard]] Status duplicate_selection();
  [[nodiscard]] Status insert_silence(uint64_t frames);   // at the start of the selection
  [[nodiscard]] Status trim_to_selection();
  [[nodiscard]] Status amplify(int32_t percent);   // 0 .. 1000 percent of the gain
  [[nodiscard]] Status normalize(int32_t peak_percent);   // peak of the edit range to this share of full scale (1 .. 100)
  [[nodiscard]] Status fade(bool in);               // fade in / out over the edit range
  [[nodiscard]] Status reverse();                   // over the edit range
  [[nodiscard]] Status invert();                    // over the edit range
  [[nodiscard]] Status silence();                   // over the edit range
  [[nodiscard]] Status resample(uint32_t new_rate);   // linear interpolation, whole sound

  // The loudest sample of the edit range (0 .. 32767). 0 when empty.
  uint32_t peak() const;

  // --- Undo and redo
  bool can_undo() const { return undo_.count() != 0; }
  bool can_redo() const { return redo_.count() != 0; }
  [[nodiscard]] Status undo();
  [[nodiscard]] Status redo();
  void clear_history();
  // Goes up at every change and undo/redo; views redraw when it moves. Load resets it to 1 and clears the saved mark.
  uint64_t revision() const { return revision_; }
  bool modified() const { return revision_ != saved_revision_; }
  void mark_saved() { saved_revision_ = revision_; }

  allocators::IAllocator& allocator() const { return allocator_; }

 private:
  struct Snapshot {
    explicit Snapshot(allocators::IAllocator& allocator) : allocator(&allocator) {}
    ~Snapshot() {
      if (allocator) release_view(*allocator, samples);
    }
    allocators::IAllocator* allocator = nullptr;
    ArrayView<int16_t> samples;
    uint64_t frames = 0;
    uint32_t channels = 0, sample_rate = 0;
    uint64_t sel_start = 0, sel_end = 0;
    uint64_t revision = 0;
  };

  [[nodiscard]] Status remember();
  void changed();
  [[nodiscard]] UniquePointer<Snapshot> capture();
  void restore(Snapshot& snap);
  void release_samples() { release_view(allocator_, samples_); samples_ = ArrayView<int16_t>(); frames_ = 0; }
  [[nodiscard]] bool allocate_samples(uint64_t frames, uint32_t channels);
  void clamp_selection();

  allocators::IAllocator& allocator_;
  ArrayView<int16_t> samples_;
  uint64_t frames_ = 0;
  uint32_t channels_ = 1, sample_rate_ = 48000;
  media::AudioFileFormat source_format_ = media::AudioFileFormat::Unknown;
  uint64_t sel_start_ = 0, sel_end_ = 0;
  List<UniquePointer<Snapshot>> undo_, redo_;
  uint64_t revision_ = 1, saved_revision_ = 1;
};

}  // namespace audioedit
