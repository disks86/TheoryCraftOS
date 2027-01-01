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

#include "VideoEditor/Media.hpp"

#include "Media/AudioStreaming.hpp"
#include "Media/ImageCodecs.hpp"
#include "Media/VideoFiles.hpp"

namespace videoedit {

namespace {

constexpr uint64_t kHeadBytes = 4096;   // what the formats are told apart by

StringView file_name(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? path : path.substr(slash + 1);
}

// Reads a whole (small) file. False if it is larger than `limit`, could not be read or memory ran out.
bool read_all(media::IByteSource& source, uint64_t limit, ByteBuffer* out, ProbeResult* why) {
  const uint64_t size = source.size();
  if (size > limit) [[unlikely]] {
    *why = ProbeResult::TooLarge;
    return false;
  }
  out->clear();
  if (!out->append_filled(size, [&](ByteView v) { return media::read_exact(source, 0, v); })) [[unlikely]] {
    *why = ProbeResult::OutOfMemory;
    return false;
  }
  return true;
}

// The sound of a file: an AVI file's own stream, a container reader's sound track, or what open_audio_stream() makes of the file.
UniquePointer<audio::IPcmSource> open_sound(media::IByteSource& file, media::VideoFileFormat format, UniquePointer<video::AviFile>* avi_file,
                                            UniquePointer<media::VideoContainerFile>* container_out, allocators::IAllocator& allocator) {
  if (format == media::VideoFileFormat::Avi) {
    UniquePointer<video::AviFile> reader = UniquePointer<video::AviFile>::make(allocator, allocator);
    if (!reader || !reader->open(file)) return UniquePointer<audio::IPcmSource>();
    const video::AviAudioInfo& info = reader->audio();
    if (!info.present || info.bytes == 0) return UniquePointer<audio::IPcmSource>();
    UniquePointer<audio::IPcmSource> pcm = media::open_wave_data_stream(reader->audio_source(), info.wave_format, allocator);
    if (pcm && avi_file) *avi_file = static_cast<UniquePointer<video::AviFile>&&>(reader);
    else if (pcm) pcm.reset();   // (nobody to keep the reader it reads from)
    return pcm;
  }
  if (format == media::VideoFileFormat::Ogg || format == media::VideoFileFormat::MpegTs || format == media::VideoFileFormat::MpegPs ||
      format == media::VideoFileFormat::Ivf || format == media::VideoFileFormat::Flv || format == media::VideoFileFormat::MpegVideo) {
    UniquePointer<media::VideoContainerFile> reader = media::open_video_container(file, format, allocator);
    if (reader && reader->audio()) {
      UniquePointer<audio::IPcmSource> pcm = media::open_container_audio_stream(*reader, file, allocator);
      if (pcm && container_out) {
        *container_out = util::move(reader);
        return pcm;
      }
    }
    if (format == media::VideoFileFormat::Ogg) return media::open_audio_stream(file, allocator);   // (the audio layer reads the Vorbis/Opus stream pages)
    return UniquePointer<audio::IPcmSource>();
  }
  return media::open_audio_stream(file, allocator);
}

bool usable_format(const audio::StreamFormat& f) {
  return (f.channels == 1 || f.channels == 2) && (f.bytes_per_sample() == 1 || f.bytes_per_sample() == 2) && f.sample_rate >= audio::StreamFormat::kMinRate &&
         f.sample_rate <= audio::StreamFormat::kMaxRate;
}

}  // namespace

const char* probe_result_text(ProbeResult result) {
  switch (result) {
    case ProbeResult::Ok: return "";
    case ProbeResult::NotFound: return "The file could not be opened.";
    case ProbeResult::Unsupported: return "It is not a video, sound or picture file that can be read.";
    case ProbeResult::NoVideoDecoder: return "The machine has no decoder for its video.";
    case ProbeResult::TooLarge: return "The picture is too large.";
    case ProbeResult::OutOfMemory: return "There is not enough memory.";
  }
  return "";
}

ProbeResult probe_media(const MediaServices& services, StringView path, allocators::IAllocator& allocator, MediaItem* out) {
  if (!services.files) [[unlikely]] return ProbeResult::NotFound;
  UniquePointer<media::IByteSource> file = services.files->open(path);
  if (!file) return ProbeResult::NotFound;
  if (!out->path.assign(path) || !out->name.assign(file_name(path))) [[unlikely]] return ProbeResult::OutOfMemory;
  ByteBuffer head(allocator);
  const uint64_t wanted = file->size() < kHeadBytes ? file->size() : kHeadBytes;
  if (!head.append_filled(wanted, [&](ByteView v) { return media::read_exact(*file, 0, v); })) [[unlikely]] return ProbeResult::NotFound;
  const media::VideoFileFormat video_format = media::detect_video_file(head.view());
  const media::ImageFormat picture_format = media::detect_image_format(head.view());
  out->has_video = out->has_audio = false;
  out->width = out->height = 0;
  out->duration_us = 0;

  ProbeResult why = ProbeResult::Unsupported;
  if (video_format != media::VideoFileFormat::Unknown) {
    if (!services.codecs || !services.clock) [[unlikely]] {
      why = ProbeResult::NoVideoDecoder;
    } else {
      video::VideoPlayer player(*services.clock, *services.codecs, allocator);
      const video::OpenResult opened = player.open_media(*file);
      if (opened == video::OpenResult::Ok && player.frame_width() && player.frame_height()) {
        out->width = player.frame_width();
        out->height = player.frame_height();
        out->duration_us = player.duration_us();
        const uint32_t frames = player.frame_count();
        player.close();
        UniquePointer<video::AviFile> avi;
        UniquePointer<media::VideoContainerFile> container;
        UniquePointer<audio::IPcmSource> sound = open_sound(*file, video_format, &avi, &container, allocator);
        out->has_audio = sound && usable_format(sound->format()) && sound->frame_count() > 0;
        out->has_video = true;
        if (frames <= 1 && !out->has_audio) {
          out->kind = MediaKind::Picture;
          out->duration_us = 0;
        } else {
          out->kind = MediaKind::Video;
          if (out->duration_us <= 0) out->duration_us = 1;
        }
        return ProbeResult::Ok;
      }
      if (opened == video::OpenResult::NoDecoder) why = ProbeResult::NoVideoDecoder;
      if (opened == video::OpenResult::OutOfMemory) [[unlikely]] return ProbeResult::OutOfMemory;
    }
  }
  if (picture_format != media::ImageFormat::Unknown) {
    ByteBuffer data(allocator);
    media::Image image(allocator);
    if (!read_all(*file, kMaxPictureFileBytes, &data, &why)) return why;
    if (media::decode_image(data.view(), &image) && image.width() && image.height()) {
      out->kind = MediaKind::Picture;
      out->width = image.width();
      out->height = image.height();
      out->has_video = true;
      return ProbeResult::Ok;
    }
  }
  // (an MP4 or WebM file without a picture comes here too: it may be sound)
  UniquePointer<audio::IPcmSource> sound = media::open_audio_stream(*file, allocator);
  if (sound && usable_format(sound->format()) && sound->frame_count() > 0) {
    out->kind = MediaKind::Audio;
    out->has_audio = true;
    const uint32_t rate = sound->format().sample_rate;
    out->duration_us = static_cast<int64_t>(static_cast<__int128>(sound->frame_count()) * 1000000 / rate);
    if (out->duration_us <= 0) out->duration_us = 1;
    return ProbeResult::Ok;
  }
  return why;
}

MediaSource::MediaSource(allocators::IAllocator& allocator) : allocator_(allocator), still_(allocator), raw_(allocator) {}

MediaSource::~MediaSource() {
  // (in this order: the readers go before the files they read)
  sound_.reset();
  sound_container_.reset();
  avi_.reset();
  player_.reset();
  sound_file_.reset();
  file_.reset();
}

UniquePointer<MediaSource> MediaSource::open(const MediaItem& item, const MediaServices& services, allocators::IAllocator& allocator) {
  UniquePointer<MediaSource> none;
  if (!services.files || item.path.empty()) return none;
  if (item.kind != MediaKind::Video && item.kind != MediaKind::Audio && item.kind != MediaKind::Picture) return none;
  UniquePointer<MediaSource> s = UniquePointer<MediaSource>::make_as<MediaSource>(allocator, allocator);
  if (!s) [[unlikely]] return none;
  s->file_ = services.files->open(item.path.view());
  if (!s->file_) return none;
  media::VideoFileFormat video_format = media::VideoFileFormat::Unknown;
  if (item.kind == MediaKind::Picture) {
    ByteBuffer data(allocator);
    ProbeResult why = ProbeResult::Ok;
    if (!read_all(*s->file_, kMaxPictureFileBytes, &data, &why) || !media::decode_image(data.view(), &s->still_) || s->still_.width() == 0) {
      // (a picture the player reads that decode_image() does not: Y4M, say)
      if (!services.codecs || !services.clock) return none;
      s->player_ = UniquePointer<video::VideoPlayer>::make(allocator, *services.clock, *services.codecs, allocator);
      if (!s->player_ || s->player_->open_media(*s->file_) != video::OpenResult::Ok) return none;
    }
    return s;
  }
  if (item.kind == MediaKind::Video) {
    if (!services.codecs || !services.clock) return none;
    ByteBuffer head(allocator);
    const uint64_t wanted = s->file_->size() < kHeadBytes ? s->file_->size() : kHeadBytes;
    if (!head.append_filled(wanted, [&](ByteView v) { return media::read_exact(*s->file_, 0, v); })) return none;
    video_format = media::detect_video_file(head.view());
    s->player_ = UniquePointer<video::VideoPlayer>::make(allocator, *services.clock, *services.codecs, allocator);
    if (!s->player_ || s->player_->open_media(*s->file_) != video::OpenResult::Ok) return none;
    if (!item.has_audio) return s;
  }
  // The sound reads the file through a source of its own (its decoder and the picture's go to different places in it).
  s->sound_file_ = services.files->open(item.path.view());
  if (s->sound_file_) s->sound_ = open_sound(*s->sound_file_, video_format, &s->avi_, &s->sound_container_, allocator);
  if (s->sound_ && usable_format(s->sound_->format())) {
    const audio::StreamFormat f = s->sound_->format();
    s->rate_ = f.sample_rate;
    s->channels_ = f.channels;
    s->bytes_ = static_cast<uint8_t>(f.bytes_per_sample());
  } else {
    s->sound_.reset();
    if (item.kind == MediaKind::Audio) return none;
  }
  return s;
}

bool MediaSource::picture(int64_t time_us, graphics::Surface* out) {
  if (!still_.empty()) {
    *out = still_.surface(0);
    return out->valid();
  }
  if (!player_) return false;
  if (time_us < 0) time_us = 0;
  if (time_us != shown_us_) {
    player_->seek(time_us);
    shown_us_ = time_us;
  }
  const graphics::Surface* p = player_->picture();
  if (!p || !p->valid()) return false;
  *out = *p;
  return true;
}

uint64_t MediaSource::sample_frames() const { return sound_ ? sound_->frame_count() : 0; }

uint32_t MediaSource::read_sound(uint64_t frame, ArrayView<int16_t> out) {
  const uint32_t wanted = static_cast<uint32_t>(out.size() / 2);
  if (!sound_ || wanted == 0) return 0;
  const uint32_t frame_bytes = uint32_t{channels_} * bytes_;
  raw_.clear();
  if (!raw_.append_unwritten(uint64_t{wanted} * frame_bytes)) [[unlikely]] return 0;
  // A stream may give less than asked (at the edge of what it holds) without being at its end: read on until it gives nothing.
  ByteView into = raw_.writable_view();
  uint64_t filled = 0;
  while (filled < into.size()) {
    const uint64_t more = sound_->read(frame + filled / frame_bytes, into.subview(filled)) / frame_bytes * frame_bytes;
    if (more == 0) break;
    filled += more;
  }
  const uint32_t got = static_cast<uint32_t>(filled / frame_bytes);
  ConstByteView raw = raw_.view();
  for (uint32_t i = 0; i < got; ++i) {
    int16_t left = 0, right = 0;
    if (bytes_ == 2) {
      const uint64_t at = uint64_t{i} * frame_bytes;
      left = static_cast<int16_t>(raw[at] | raw[at + 1] << 8);
      right = channels_ == 2 ? static_cast<int16_t>(raw[at + 2] | raw[at + 3] << 8) : left;
    } else {
      const uint64_t at = uint64_t{i} * frame_bytes;
      left = static_cast<int16_t>((raw[at] - 128) << 8);
      right = channels_ == 2 ? static_cast<int16_t>((raw[at + 1] - 128) << 8) : left;
    }
    out[2 * uint64_t{i}] = left;
    out[2 * uint64_t{i} + 1] = right;
  }
  return got;
}

MediaSource* SourcePool::get(const MediaItem& item) {
  ++clock_;
  for (uint64_t i = 0; i < entries_.count(); ++i) {
    Entry& e = *entries_[i];
    if (e.id != item.id) continue;
    if (!e.path.equals(item.path.view())) {   // (another file under the same id)
      static_cast<void>(entries_.remove_at(i));
      break;
    }
    e.used = clock_;
    return e.failed ? nullptr : e.source.get();
  }
  UniquePointer<Entry> fresh = UniquePointer<Entry>::make(allocator_, allocator_);
  if (!fresh || !fresh->path.assign(item.path.view())) [[unlikely]] return nullptr;
  fresh->id = item.id;
  fresh->used = clock_;
  fresh->source = MediaSource::open(item, services_, allocator_);
  fresh->failed = !fresh->source;
  if (entries_.count() >= kMaxOpen) {   // the one used longest ago goes
    uint64_t oldest = 0;
    for (uint64_t i = 1; i < entries_.count(); ++i)
      if (entries_[i]->used < entries_[oldest]->used) oldest = i;
    static_cast<void>(entries_.remove_at(oldest));
  }
  MediaSource* source = fresh->source.get();
  if (!entries_.push_back(static_cast<UniquePointer<Entry>&&>(fresh))) [[unlikely]] return nullptr;
  return source;
}

void SourcePool::forget(uint32_t id) {
  for (uint64_t i = 0; i < entries_.count(); ++i) {
    if (entries_[i]->id == id) {
      static_cast<void>(entries_.remove_at(i));
      return;
    }
  }
}

}  // namespace videoedit
