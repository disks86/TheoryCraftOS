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

#include "AudioEditor/Document.hpp"

#include "Utility/Move.hpp"
#include "Utility/StringView.hpp"

namespace audioedit {

namespace {

constexpr uint8_t kProjectMagic[8] = {'T', 'C', 'A', 'U', 'D', 'I', 'O', '1'};
constexpr uint64_t kProjectHeader = 24;

uint32_t read_u32(ConstByteView d, uint64_t at) {
  return uint32_t{d[at]} | (uint32_t{d[at + 1]} << 8) | (uint32_t{d[at + 2]} << 16) | (uint32_t{d[at + 3]} << 24);
}
uint64_t read_u64(ConstByteView d, uint64_t at) {
  return uint64_t{read_u32(d, at)} | (uint64_t{read_u32(d, at + 4)} << 32);
}

int16_t clamp16(int64_t v) {
  if (v > 32767) return 32767;
  if (v < -32768) return -32768;
  return static_cast<int16_t>(v);
}

}  // namespace

const char* status_text(Status status) {
  switch (status) {
    case Status::Ok: return "OK";
    case Status::OutOfMemory: return "There is not enough memory.";
    case Status::Empty: return "There is no sound to work on.";
    case Status::NoSelection: return "Select a part of the sound first.";
    case Status::OutOfRange: return "That range goes beyond the sound.";
    case Status::Unsupported: return "That file is not a sound format the editor can read.";
    case Status::DecodeFailed: return "The sound could not be decoded. The file may be damaged.";
    case Status::FileTooLarge: return "The sound is too large to load.";
    case Status::NoEncoder: return "There is no encoder for that format. Choose one of the formats in the Export dialog.";
    case Status::BadSettings: return "The settings or file are not valid.";
  }
  return "The change could not be made.";
}

const FormatInfo& format_info(Format format) {
  static const FormatInfo kFormats[] = {
      {Format::Wav, media::AudioFileFormat::Wav, "WAV Sound", ".wav", false},
      {Format::Aiff, media::AudioFileFormat::Aiff, "AIFF Sound", ".aiff", false},
      {Format::Au, media::AudioFileFormat::Au, "AU Sound", ".au", false},
      {Format::Flac, media::AudioFileFormat::Flac, "FLAC Sound", ".flac", false},
      {Format::Aac, media::AudioFileFormat::Aac, "AAC Sound", ".aac", true},
      {Format::Mp3, media::AudioFileFormat::Mp3, "MP3 Sound", ".mp3", true},
      {Format::Vorbis, media::AudioFileFormat::Vorbis, "Ogg Vorbis Sound", ".ogg", true},
      {Format::Opus, media::AudioFileFormat::Opus, "Ogg Opus Sound", ".opus", true},
      {Format::WavPack, media::AudioFileFormat::WavPack, "WavPack Sound", ".wv", false},
      {Format::Tta, media::AudioFileFormat::Tta, "TTA Sound", ".tta", false},
      {Format::Qoa, media::AudioFileFormat::Qoa, "QOA Sound", ".qoa", true},
      {Format::Caf, media::AudioFileFormat::Caf, "CAF Sound", ".caf", false},
      {Format::Alac, media::AudioFileFormat::Mp4, "ALAC Sound", ".m4a", false},
      {Format::OggFlac, media::AudioFileFormat::Flac, "Ogg FLAC Sound", ".oga", false},
      {Format::Speex, media::AudioFileFormat::Speex, "Ogg Speex Sound", ".spx", true},
  };
  const uint32_t index = static_cast<uint32_t>(format);
  return kFormats[index < static_cast<uint32_t>(Format::kCount) ? index : 0];
}

bool format_for_name(StringView path, Format* out) {
  static const char* kExt[] = {".wav", ".aiff", ".aif", ".au", ".flac", ".aac", ".mp3", ".ogg", ".opus",
                               ".wv", ".tta", ".qoa", ".caf", ".m4a", ".oga", ".spx"};
  static const Format kFmt[] = {Format::Wav, Format::Aiff, Format::Aiff, Format::Au, Format::Flac, Format::Aac,
                               Format::Mp3, Format::Vorbis, Format::Opus, Format::WavPack, Format::Tta, Format::Qoa,
                               Format::Caf, Format::Alac, Format::OggFlac, Format::Speex};
  const uint64_t slash = path.rfind('/');
  for (uint64_t i = 0; i < sizeof(kExt) / sizeof(kExt[0]); ++i) {
    const StringView e(kExt[i]);
    if (path.size() > e.size() && path.last(e.size()).equals_ignore_case(e)) {
      const uint64_t dot = path.size() - e.size();
      if (slash == StringView::npos || dot > slash) {
        if (out) *out = kFmt[i];
        return true;
      }
    }
  }
  return false;
}

bool is_audio_name(StringView path) {
  static const char* kExt[] = {".wav", ".wave", ".aif", ".aiff", ".au", ".snd", ".flac", ".ogg", ".oga", ".opus",
                               ".mp3", ".aac", ".m4a", ".mp4", ".mov", ".weba", ".webm", ".mka", ".tcaudio",
                               ".wv", ".tta", ".qoa", ".caf", ".spx"};
  const uint64_t slash = path.rfind('/');
  for (const char* ext : kExt) {
    const StringView e(ext);
    if (path.size() > e.size() && path.last(e.size()).equals_ignore_case(e)) {
      const uint64_t dot = path.size() - e.size();
      if (slash == StringView::npos || dot > slash) return true;
    }
  }
  return false;
}

Document::Document(allocators::IAllocator& allocator) : allocator_(allocator), undo_(allocator), redo_(allocator) {}

Document::~Document() {
  clear_history();
  release_samples();
}

void Document::changed() { ++revision_; }

void Document::clamp_selection() {
  if (sel_start_ > frames_) sel_start_ = frames_;
  if (sel_end_ > frames_) sel_end_ = frames_;
  if (sel_end_ < sel_start_) sel_end_ = sel_start_;
}

void Document::set_selection(uint64_t start, uint64_t end) {
  if (start > frames_) start = frames_;
  if (end > frames_) end = frames_;
  if (end < start) end = start;
  sel_start_ = start;
  sel_end_ = end;
}

bool Document::edit_range(uint64_t* start, uint64_t* end) const {
  if (frames_ == 0) return false;
  if (has_selection()) {
    *start = sel_start_;
    *end = sel_end_;
  } else {
    *start = 0;
    *end = frames_;
  }
  return true;
}

bool Document::allocate_samples(uint64_t frames, uint32_t channels) {
  if (channels != 1 && channels != 2) return false;
  if (frames > kMaxFrames) return false;
  if (frames == 0) {
    release_samples();
    return true;
  }
  if (frames > kMaxSamples / channels) return false;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, frames * channels);
  if (fresh.empty()) return false;
  release_samples();
  samples_ = fresh;
  frames_ = frames;
  channels_ = channels;
  return true;
}

UniquePointer<Document::Snapshot> Document::capture() {
  UniquePointer<Snapshot> snap = UniquePointer<Snapshot>::make(allocator_, allocator_);
  if (!snap) return UniquePointer<Snapshot>();
  snap->frames = frames_;
  snap->channels = channels_;
  snap->sample_rate = sample_rate_;
  snap->sel_start = sel_start_;
  snap->sel_end = sel_end_;
  snap->revision = revision_;
  if (samples_.size() != 0) {
    snap->samples = allocate_view<int16_t>(allocator_, samples_.size());
    if (snap->samples.empty()) return UniquePointer<Snapshot>();
    (void)snap->samples.copy_from(ArrayView<const int16_t>(samples_.data(), samples_.size()));
  }
  return snap;
}

void Document::restore(Snapshot& snap) {
  release_samples();
  samples_ = snap.samples;
  snap.samples = ArrayView<int16_t>();
  frames_ = snap.frames;
  channels_ = snap.channels;
  sample_rate_ = snap.sample_rate;
  sel_start_ = snap.sel_start;
  sel_end_ = snap.sel_end;
  revision_ = snap.revision;
}

Status Document::remember() {
  UniquePointer<Snapshot> snap = capture();
  if (!snap) return Status::OutOfMemory;
  if (undo_.count() >= kMaxUndo) (void)undo_.remove_at(0);
  if (!undo_.push_back(util::move(snap))) return Status::OutOfMemory;
  redo_.clear();
  return Status::Ok;
}

void Document::clear_history() {
  undo_.clear();
  redo_.clear();
}

Status Document::undo() {
  if (undo_.count() == 0) return Status::NoSelection;
  UniquePointer<Snapshot> pending = capture();
  if (!pending) return Status::OutOfMemory;
  UniquePointer<Snapshot> snap = util::move(undo_[undo_.count() - 1]);
  (void)undo_.remove_at(undo_.count() - 1);
  if (!snap) return Status::OutOfMemory;
  restore(*snap);
  if (!redo_.push_back(util::move(pending))) {
    // The current state could not be kept; undo stays done, redo is merely unavailable.
  }
  return Status::Ok;
}

Status Document::redo() {
  if (redo_.count() == 0) return Status::NoSelection;
  UniquePointer<Snapshot> pending = capture();
  if (!pending) return Status::OutOfMemory;
  UniquePointer<Snapshot> snap = util::move(redo_[redo_.count() - 1]);
  (void)redo_.remove_at(redo_.count() - 1);
  if (!snap) return Status::OutOfMemory;
  restore(*snap);
  (void)undo_.push_back(util::move(pending));
  return Status::Ok;
}

Status Document::create(uint32_t sample_rate, uint32_t channels, uint64_t frames) {
  if (sample_rate < 4000 || sample_rate > 192000 || (channels != 1 && channels != 2) || frames == 0 || frames > kMaxFrames) return Status::BadSettings;
  clear_history();
  if (!allocate_samples(frames, channels)) return Status::OutOfMemory;
  samples_.fill(0);
  sample_rate_ = sample_rate;
  source_format_ = media::AudioFileFormat::Unknown;
  sel_start_ = sel_end_ = 0;
  revision_ = 1;
  saved_revision_ = 1;
  return Status::Ok;
}

void Document::reset_empty(uint32_t sample_rate, uint32_t channels) {
  clear_history();
  release_samples();
  sample_rate_ = sample_rate >= 4000 && sample_rate <= 192000 ? sample_rate : 48000;
  channels_ = channels == 1 ? 1 : 2;
  source_format_ = media::AudioFileFormat::Unknown;
  sel_start_ = sel_end_ = 0;
  revision_ = 1;
  saved_revision_ = 1;
}

Status Document::load_project(ConstByteView data) {
  if (data.size() < kProjectHeader) return Status::BadSettings;
  for (uint64_t i = 0; i < 8; ++i)
    if (data[i] != kProjectMagic[i]) return Status::BadSettings;
  const uint32_t rate = read_u32(data, 8), channels = read_u32(data, 12);
  const uint64_t frames = read_u64(data, 16);
  if (rate < 4000 || rate > 192000 || (channels != 1 && channels != 2)) return Status::BadSettings;
  if (frames == 0 || frames > kMaxFrames || frames > kMaxSamples / channels) return Status::BadSettings;
  const uint64_t count = frames * channels;
  if (count > (UINT64_MAX / 2) || count * 2 != data.size() - kProjectHeader) return Status::BadSettings;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, count);
  if (fresh.empty()) return Status::OutOfMemory;
  for (uint64_t i = 0; i < count; ++i) {
    const uint16_t u = uint16_t{data[kProjectHeader + i * 2]} | (uint16_t{data[kProjectHeader + i * 2 + 1]} << 8);
    fresh[i] = static_cast<int16_t>(u);
  }
  clear_history();
  release_samples();
  samples_ = fresh;
  frames_ = frames;
  channels_ = channels;
  sample_rate_ = rate;
  source_format_ = media::AudioFileFormat::Unknown;
  sel_start_ = sel_end_ = 0;
  revision_ = 1;
  saved_revision_ = 1;
  return Status::Ok;
}

Status Document::load(ConstByteView data) {
  if (data.size() >= 8) {
    bool magic = true;
    for (uint64_t i = 0; i < 8; ++i)
      if (data[i] != kProjectMagic[i]) {
        magic = false;
        break;
      }
    if (magic) return load_project(data);
  }
  media::AudioData audio(allocator_);
  media::AudioFileFormat detected = media::AudioFileFormat::Unknown;
  if (!media::decode_audio(data, &audio, &detected)) return Status::DecodeFailed;
  const audio::StreamFormat& f = audio.format();
  if (!f.valid() || audio.frame_count() == 0) return Status::DecodeFailed;
  if (audio.frame_count() > kMaxFrames) return Status::FileTooLarge;
  const uint64_t count = audio.samples().size();
  if (count == 0 || count > kMaxSamples) return Status::FileTooLarge;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, count);
  if (fresh.empty()) return Status::OutOfMemory;
  (void)fresh.copy_from(ArrayView<int16_t>(audio.samples().data(), audio.samples().size()));
  clear_history();
  release_samples();
  samples_ = fresh;
  frames_ = audio.frame_count();
  channels_ = f.channels;
  sample_rate_ = f.sample_rate;
  source_format_ = detected;
  sel_start_ = sel_end_ = 0;
  revision_ = 1;
  saved_revision_ = 1;
  return Status::Ok;
}

Status Document::save_project(ByteBuffer* out, bool selection_only) const {
  if (!out) return Status::BadSettings;
  out->clear();
  uint64_t a = 0, b = frames_;
  if (selection_only) {
    if (!has_selection()) return Status::NoSelection;
    a = sel_start_;
    b = sel_end_;
  }
  if (frames_ == 0 || b <= a) return Status::Empty;
  const uint64_t count = (b - a) * channels_;
  const uint64_t payload = count * 2;
  if (payload > UINT64_MAX - kProjectHeader || !out->reserve_more(kProjectHeader + payload)) return Status::OutOfMemory;
  (void)out->append(ConstByteView(kProjectMagic, 8));
  (void)out->put32(sample_rate_);
  (void)out->put32(channels_);
  (void)out->put32(static_cast<uint32_t>(b - a));
  (void)out->put32(static_cast<uint32_t>((b - a) >> 32));
  for (uint64_t i = a * channels_; i < b * channels_; ++i) (void)out->put16(static_cast<uint16_t>(samples_[i]));
  return Status::Ok;
}

Status Document::encode(Format format, ByteBuffer* out, bool selection_only, uint32_t aac_bitrate) const {
  if (!out) return Status::BadSettings;
  if (static_cast<uint32_t>(format) >= static_cast<uint32_t>(Format::kCount)) return Status::NoEncoder;
  out->clear();
  uint64_t a = 0, b = frames_;
  if (selection_only) {
    if (!has_selection()) return Status::NoSelection;
    a = sel_start_;
    b = sel_end_;
  }
  if (frames_ == 0 || b <= a) return Status::Empty;
  const uint64_t len = b - a;
  audio::StreamFormat f;
  f.sample_rate = sample_rate_;
  f.channels = static_cast<uint8_t>(channels_);
  f.type = audio::SampleType::S16;
  media::AudioData audio(allocator_);
  if (!audio.create(f, len)) return Status::OutOfMemory;
  (void)audio.samples().copy_from(ArrayView<const int16_t>(samples_.data() + a * channels_, len * channels_));
  const FormatInfo& info = format_info(format);
  if (format == Format::Aac) {
    if (!media::encode_aac(audio, aac_bitrate, out)) return Status::OutOfMemory;
    return Status::Ok;
  }
  if (format == Format::Mp3) {
    if (!media::encode_mp3(audio, aac_bitrate, out)) return Status::BadSettings;
    return Status::Ok;
  }
  if (format == Format::Vorbis) {
    if (!media::encode_vorbis(audio, out)) return Status::OutOfMemory;
    return Status::Ok;
  }
  if (format == Format::Opus) {
    if (!media::encode_opus(audio, aac_bitrate, out)) return Status::OutOfMemory;
    return Status::Ok;
  }
  if (format == Format::Alac) {
    if (!media::encode_alac_m4a(audio, out)) return Status::OutOfMemory;
    return Status::Ok;
  }
  if (format == Format::OggFlac) {
    if (!media::encode_ogg_flac(audio, out)) return Status::OutOfMemory;
    return Status::Ok;
  }
  if (format == Format::Speex) {
    if (!media::encode_speex(audio, out)) return Status::OutOfMemory;
    return Status::Ok;
  }
  if (!media::encode_audio(audio, info.file_format, out)) return Status::OutOfMemory;
  return Status::Ok;
}

Status Document::copy(Clipboard* out) const {
  if (!out) return Status::BadSettings;
  if (!has_selection()) return Status::NoSelection;
  const uint64_t len = sel_end_ - sel_start_;
  const uint64_t count = len * channels_;
  if (out->allocator) release_view(*out->allocator, out->samples);
  out->allocator = &allocator_;
  out->samples = ArrayView<int16_t>();
  out->frames = out->channels = out->sample_rate = 0;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, count);
  if (fresh.empty()) return Status::OutOfMemory;
  (void)fresh.copy_from(ArrayView<const int16_t>(samples_.data() + sel_start_ * channels_, count));
  out->samples = fresh;
  out->frames = len;
  out->channels = channels_;
  out->sample_rate = sample_rate_;
  return Status::Ok;
}

Status Document::delete_selection() {
  if (!has_selection()) return Status::NoSelection;
  const uint64_t a = sel_start_, b = sel_end_, removed = b - a;
  const uint64_t new_frames = frames_ - removed;
  const Status s = remember();
  if (s != Status::Ok) return s;
  if (new_frames == 0) {
    release_samples();
  } else {
    ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, new_frames * channels_);
    if (fresh.empty()) {
      (void)undo_.remove_at(undo_.count() - 1);
      return Status::OutOfMemory;
    }
    if (a > 0) (void)fresh.first(a * channels_).copy_from(ArrayView<const int16_t>(samples_.data(), a * channels_));
    if (b < frames_) (void)fresh.subview(a * channels_).copy_from(ArrayView<const int16_t>(samples_.data() + b * channels_, (frames_ - b) * channels_));
    release_samples();
    samples_ = fresh;
    frames_ = new_frames;
  }
  sel_start_ = sel_end_ = a > frames_ ? frames_ : a;
  changed();
  return Status::Ok;
}

Status Document::cut(Clipboard* out) {
  if (!out) return Status::BadSettings;
  const Status c = copy(out);
  if (c != Status::Ok) return c;
  return delete_selection();
}

Status Document::paste(const Clipboard& clip) {
  if (clip.frames == 0 || clip.samples.empty() || (clip.channels != 1 && clip.channels != 2) || clip.sample_rate == 0) return Status::Empty;
  if (frames_ == 0) {
    if (clip.sample_rate < 4000 || clip.sample_rate > 192000) return Status::BadSettings;
    sample_rate_ = clip.sample_rate;
    channels_ = clip.channels;
  }
  // Convert the clipboard to this document's rate and channel count.
  uint64_t out_frames = clip.frames;
  if (clip.sample_rate != sample_rate_) {
    const uint64_t scaled = clip.frames * uint64_t{sample_rate_} / uint64_t{clip.sample_rate};
    out_frames = scaled ? scaled : 1;
  }
  if (out_frames > kMaxFrames) return Status::FileTooLarge;
  const uint64_t removed = has_selection() ? selection_frames() : 0;
  if (frames_ - removed > kMaxFrames - out_frames) return Status::FileTooLarge;
  ArrayView<int16_t> prepared = allocate_view<int16_t>(allocator_, out_frames * channels_);
  if (prepared.empty()) return Status::OutOfMemory;
  const uint64_t src_frames = clip.frames;
  for (uint64_t i = 0; i < out_frames; ++i) {
    uint64_t i0 = 0, i1 = 0;
    uint64_t frac = 0, den = 1;
    if (out_frames == 1 || src_frames == 1) {
      i0 = i1 = src_frames == 1 ? 0 : (i * (src_frames - 1)) / (out_frames > 1 ? out_frames - 1 : 1);
    } else {
      const uint64_t num = i * (src_frames - 1);
      i0 = num / (out_frames - 1);
      frac = num % (out_frames - 1);
      den = out_frames - 1;
      i1 = i0 + 1 < src_frames ? i0 + 1 : i0;
    }
    for (uint32_t c = 0; c < channels_; ++c) {
      int32_t v0 = 0, v1 = 0;
      if (clip.channels == channels_) {
        v0 = clip.samples[i0 * channels_ + c];
        v1 = clip.samples[i1 * channels_ + c];
      } else if (clip.channels == 1) {
        v0 = clip.samples[i0];
        v1 = clip.samples[i1];
      } else {
        v0 = (int32_t{clip.samples[i0 * 2]} + int32_t{clip.samples[i0 * 2 + 1]}) / 2;
        v1 = (int32_t{clip.samples[i1 * 2]} + int32_t{clip.samples[i1 * 2 + 1]}) / 2;
      }
      const int64_t interp = int64_t{v0} * static_cast<int64_t>(den - frac) + int64_t{v1} * static_cast<int64_t>(frac);
      prepared[i * channels_ + c] = clamp16(interp / static_cast<int64_t>(den));
    }
  }
  const Status s = remember();
  if (s != Status::Ok) {
    release_view(allocator_, prepared);
    return s;
  }
  const uint64_t a = has_selection() ? sel_start_ : (sel_start_ <= frames_ ? sel_start_ : frames_);
  const uint64_t b = a + removed;
  const uint64_t new_frames = frames_ - removed + out_frames;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, new_frames * channels_);
  if (fresh.empty()) {
    (void)undo_.remove_at(undo_.count() - 1);
    release_view(allocator_, prepared);
    return Status::OutOfMemory;
  }
  if (a > 0) (void)fresh.first(a * channels_).copy_from(ArrayView<const int16_t>(samples_.data(), a * channels_));
  (void)fresh.subview(a * channels_, out_frames * channels_).copy_from(ArrayView<const int16_t>(prepared.data(), prepared.size()));
  if (b < frames_) (void)fresh.subview((a + out_frames) * channels_).copy_from(ArrayView<const int16_t>(samples_.data() + b * channels_, (frames_ - b) * channels_));
  release_view(allocator_, prepared);
  release_samples();
  samples_ = fresh;
  frames_ = new_frames;
  sel_start_ = a;
  sel_end_ = a + out_frames;
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::duplicate_selection() {
  if (!has_selection()) return Status::NoSelection;
  const uint64_t a = sel_start_, b = sel_end_, len = b - a;
  if (frames_ > kMaxFrames - len) return Status::FileTooLarge;
  const uint64_t new_frames = frames_ + len;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, new_frames * channels_);
  if (fresh.empty()) return Status::OutOfMemory;
  if (b > 0) (void)fresh.first(b * channels_).copy_from(ArrayView<const int16_t>(samples_.data(), b * channels_));
  (void)fresh.subview(b * channels_, len * channels_).copy_from(ArrayView<const int16_t>(samples_.data() + a * channels_, len * channels_));
  if (frames_ > b) (void)fresh.subview((b + len) * channels_).copy_from(ArrayView<const int16_t>(samples_.data() + b * channels_, (frames_ - b) * channels_));
  const Status s = remember();
  if (s != Status::Ok) {
    release_view(allocator_, fresh);
    return s;
  }
  release_samples();
  samples_ = fresh;
  frames_ = new_frames;
  sel_start_ = b;
  sel_end_ = b + len;
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::insert_silence(uint64_t frames) {
  if (frames == 0) return Status::BadSettings;
  if (frames > kMaxFrames || frames_ > kMaxFrames - frames) return Status::FileTooLarge;
  const uint64_t a = has_selection() ? sel_start_ : (sel_start_ <= frames_ ? sel_start_ : frames_);
  const uint64_t new_frames = frames_ + frames;
  const Status s = remember();
  if (s != Status::Ok) return s;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, new_frames * channels_);
  if (fresh.empty()) {
    (void)undo_.remove_at(undo_.count() - 1);
    return Status::OutOfMemory;
  }
  if (a > 0) (void)fresh.first(a * channels_).copy_from(ArrayView<const int16_t>(samples_.data(), a * channels_));
  (void)fresh.subview(a * channels_, frames * channels_).fill(0);
  if (frames_ > a) (void)fresh.subview((a + frames) * channels_).copy_from(ArrayView<const int16_t>(samples_.data() + a * channels_, (frames_ - a) * channels_));
  release_samples();
  samples_ = fresh;
  frames_ = new_frames;
  sel_start_ = a;
  sel_end_ = a + frames;
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::trim_to_selection() {
  if (!has_selection()) return Status::NoSelection;
  const uint64_t a = sel_start_, len = sel_end_ - sel_start_;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, len * channels_);
  if (fresh.empty()) return Status::OutOfMemory;
  (void)fresh.copy_from(ArrayView<const int16_t>(samples_.data() + a * channels_, len * channels_));
  const Status s = remember();
  if (s != Status::Ok) {
    release_view(allocator_, fresh);
    return s;
  }
  release_samples();
  samples_ = fresh;
  frames_ = len;
  sel_start_ = 0;
  sel_end_ = len;
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::amplify(int32_t percent) {
  if (percent < 0 || percent > 1000) return Status::BadSettings;
  uint64_t a = 0, b = 0;
  if (!edit_range(&a, &b)) return Status::Empty;
  const Status s = remember();
  if (s != Status::Ok) return s;
  for (uint64_t i = a * channels_; i < b * channels_; ++i) {
    const int64_t v = int64_t{samples_[i]} * percent;
    samples_[i] = clamp16(v >= 0 ? (v + 50) / 100 : (v - 50) / 100);
  }
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

uint32_t Document::peak() const {
  uint64_t a = 0, b = 0;
  if (!edit_range(&a, &b)) return 0;
  uint32_t loudest = 0;
  for (uint64_t i = a * channels_; i < b * channels_; ++i) {
    const int32_t v = samples_[i];
    const uint32_t mag = static_cast<uint32_t>(v < 0 ? -v : v);
    if (mag > loudest) loudest = mag;
  }
  return loudest;
}

Status Document::normalize(int32_t peak_percent) {
  if (peak_percent < 1 || peak_percent > 100) return Status::BadSettings;
  uint64_t a = 0, b = 0;
  if (!edit_range(&a, &b)) return Status::Empty;
  const uint32_t loudest = peak();
  if (loudest == 0) return Status::Empty;
  const uint64_t target = (uint64_t{32767} * static_cast<uint64_t>(peak_percent)) / 100;
  const Status s = remember();
  if (s != Status::Ok) return s;
  for (uint64_t i = a * channels_; i < b * channels_; ++i) {
    const int64_t v = int64_t{samples_[i]} * static_cast<int64_t>(target);
    const int64_t r = v >= 0 ? (v + loudest / 2) / loudest : (v - loudest / 2) / loudest;
    samples_[i] = clamp16(r);
  }
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::fade(bool in) {
  uint64_t a = 0, b = 0;
  if (!edit_range(&a, &b)) return Status::Empty;
  const uint64_t n = b - a;
  const Status s = remember();
  if (s != Status::Ok) return s;
  for (uint64_t i = 0; i < n; ++i) {
    const uint64_t num = in ? i : (n - 1 - i);
    const uint64_t den = n > 1 ? n - 1 : 1;
    for (uint32_t c = 0; c < channels_; ++c) {
      const uint64_t at = (a + i) * channels_ + c;
      const int64_t v = int64_t{samples_[at]} * static_cast<int64_t>(num);
      samples_[at] = clamp16(static_cast<int64_t>(den) && v >= 0 ? (v + static_cast<int64_t>(den) / 2) / static_cast<int64_t>(den)
                                                                : (v - static_cast<int64_t>(den) / 2) / static_cast<int64_t>(den));
    }
  }
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::reverse() {
  uint64_t a = 0, b = 0;
  if (!edit_range(&a, &b)) return Status::Empty;
  const Status s = remember();
  if (s != Status::Ok) return s;
  const uint64_t n = b - a;
  for (uint64_t i = 0; i < n / 2; ++i) {
    for (uint32_t c = 0; c < channels_; ++c) {
      int16_t& x = samples_[(a + i) * channels_ + c];
      int16_t& y = samples_[(b - 1 - i) * channels_ + c];
      const int16_t t = x;
      x = y;
      y = t;
    }
  }
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::invert() {
  uint64_t a = 0, b = 0;
  if (!edit_range(&a, &b)) return Status::Empty;
  const Status s = remember();
  if (s != Status::Ok) return s;
  for (uint64_t i = a * channels_; i < b * channels_; ++i) samples_[i] = clamp16(-int32_t{samples_[i]});
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::silence() {
  uint64_t a = 0, b = 0;
  if (!edit_range(&a, &b)) return Status::Empty;
  const Status s = remember();
  if (s != Status::Ok) return s;
  (void)samples_.subview(a * channels_, (b - a) * channels_).fill(0);
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

Status Document::resample(uint32_t new_rate) {
  if (new_rate < 4000 || new_rate > 192000) return Status::BadSettings;
  if (frames_ == 0) return Status::Empty;
  if (new_rate == sample_rate_) return Status::Ok;
  const uint64_t new_frames = (frames_ * uint64_t{new_rate} + uint64_t{sample_rate_} / 2) / uint64_t{sample_rate_};
  if (new_frames == 0 || new_frames > kMaxFrames) return Status::FileTooLarge;
  ArrayView<int16_t> fresh = allocate_view<int16_t>(allocator_, new_frames * channels_);
  if (fresh.empty()) return Status::OutOfMemory;
  for (uint64_t i = 0; i < new_frames; ++i) {
    uint64_t i0 = 0, i1 = 0, frac = 0, den = 1;
    if (new_frames == 1 || frames_ == 1) {
      i0 = i1 = frames_ == 1 ? 0 : (i * (frames_ - 1)) / (new_frames > 1 ? new_frames - 1 : 1);
    } else {
      const uint64_t num = i * (frames_ - 1);
      i0 = num / (new_frames - 1);
      frac = num % (new_frames - 1);
      den = new_frames - 1;
      i1 = i0 + 1 < frames_ ? i0 + 1 : i0;
    }
    for (uint32_t c = 0; c < channels_; ++c) {
      const int32_t v0 = samples_[i0 * channels_ + c], v1 = samples_[i1 * channels_ + c];
      const int64_t interp = int64_t{v0} * static_cast<int64_t>(den - frac) + int64_t{v1} * static_cast<int64_t>(frac);
      fresh[i * channels_ + c] = clamp16(interp / static_cast<int64_t>(den));
    }
  }
  const Status s = remember();
  if (s != Status::Ok) {
    release_view(allocator_, fresh);
    return s;
  }
  const uint64_t old_start = sel_start_, old_end = sel_end_;
  release_samples();
  samples_ = fresh;
  frames_ = new_frames;
  sel_start_ = old_start * new_rate / sample_rate_;
  sel_end_ = old_end * new_rate / sample_rate_;
  sample_rate_ = new_rate;
  clamp_selection();
  source_format_ = media::AudioFileFormat::Unknown;
  changed();
  return Status::Ok;
}

}  // namespace audioedit
