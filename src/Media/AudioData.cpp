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

#include "Media/AudioData.hpp"
#include "Media/AudioCodecs.hpp"


namespace media {

const char* audio_format_name(AudioFileFormat format) {
  switch (format) {
    case AudioFileFormat::Wav: return "WAV";
    case AudioFileFormat::Aiff: return "AIFF";
    case AudioFileFormat::Au: return "AU";
    case AudioFileFormat::Flac: return "FLAC";
    case AudioFileFormat::Vorbis: return "Ogg Vorbis";
    case AudioFileFormat::Mp3: return "MP3";
    case AudioFileFormat::Aac: return "AAC";
    case AudioFileFormat::Opus: return "Ogg Opus";
    case AudioFileFormat::Mp4: return "MP4";
    case AudioFileFormat::Midi: return "MIDI";
    case AudioFileFormat::Webm: return "WebM";
    case AudioFileFormat::WavPack: return "WavPack";
    case AudioFileFormat::Tta: return "TTA";
    case AudioFileFormat::Qoa: return "QOA";
    case AudioFileFormat::Caf: return "CAF";
    case AudioFileFormat::Speex: return "Ogg Speex";
    case AudioFileFormat::Unknown: break;
  }
  return "unknown";
}

AudioFileFormat detect_audio_format(ConstByteView d) {
  auto starts = [&](const char* tag, uint32_t at) {
    if (d.size() < at + 4) return false;
    for (uint32_t i = 0; i < 4; ++i)
      if (d[at + i] != static_cast<uint8_t>(tag[i])) return false;
    return true;
  };
  if (starts("RIFF", 0) && starts("WAVE", 8)) return AudioFileFormat::Wav;
  if (starts("MThd", 0) || (starts("RIFF", 0) && starts("RMID", 8))) return AudioFileFormat::Midi;
  if (starts("FORM", 0) && (starts("AIFF", 8) || starts("AIFC", 8))) return AudioFileFormat::Aiff;
  if (starts(".snd", 0)) return AudioFileFormat::Au;
  if (starts("fLaC", 0)) return AudioFileFormat::Flac;
  if (starts("wvpk", 0)) return AudioFileFormat::WavPack;
  if (starts("TTA1", 0)) return AudioFileFormat::Tta;
  if (starts("ID3", 0) && d.size() >= 10) {  // (TTA may follow an ID3v2 tag)
    const uint64_t size = (static_cast<uint64_t>(d[6] & 0x7F) << 21) | (static_cast<uint64_t>(d[7] & 0x7F) << 14) |
                          (static_cast<uint64_t>(d[8] & 0x7F) << 7) | static_cast<uint64_t>(d[9] & 0x7F);
    if (size <= d.size() - 10 && starts("TTA1", 10 + static_cast<uint32_t>(size))) return AudioFileFormat::Tta;
  }
  if (starts("qoaf", 0)) return AudioFileFormat::Qoa;
  if (starts("caff", 0) && d.size() >= 8 && d[4] == 0 && d[5] == 1) return AudioFileFormat::Caf;
  // WebM / Matroska: the EBML header (the sound of the file is its Opus or Vorbis track).
  if (d.size() >= 4 && d[0] == 0x1A && d[1] == 0x45 && d[2] == 0xDF && d[3] == 0xA3) return AudioFileFormat::Webm;
  // MP4/M4A: an 'ftyp' box right at the start (whether it has audio is for the decoder to say).
  if (starts("ftyp", 4)) return AudioFileFormat::Mp4;
  // AAC in ADTS framing: sync, layer 0, and a second header where the first frame ends.
  if (looks_like_adts(d)) return AudioFileFormat::Aac;
  // MP3 has no signature: an ID3v2 tag, or an MPEG audio frame header (sync, Layer III, a real bitrate and sample rate) right at the start.
  if (d.size() >= 10 && d[0] == 'I' && d[1] == 'D' && d[2] == '3' && d[3] < 0xFF) return AudioFileFormat::Mp3;
  if (d.size() >= 4 && d[0] == 0xFF && (d[1] & 0xE0) == 0xE0 && ((d[1] >> 1) & 3) != 0 && ((d[1] >> 3) & 3) != 1 && (d[2] >> 4) != 15 && (d[2] >> 4) != 0 && ((d[2] >> 2) & 3) != 3)
    return AudioFileFormat::Mp3;
  // Ogg holds many codecs: only a first packet that is a Vorbis identification header or an OpusHead counts (the first page's lacing table is
  // 27 bytes in, then the packet).
  if (starts("OggS", 0) && d.size() > 27 + 7) {
    const uint32_t body = 27 + d[26];
    if (d.size() >= body + 5 && d[body] == 0x7F && d[body + 1] == 'F' && d[body + 2] == 'L' && d[body + 3] == 'A' && d[body + 4] == 'C')
      return AudioFileFormat::Flac;
    if (d.size() >= body + 7 && d[body] == 1 && d[body + 1] == 'v' && d[body + 2] == 'o' && d[body + 3] == 'r' && d[body + 4] == 'b' && d[body + 5] == 'i' && d[body + 6] == 's')
      return AudioFileFormat::Vorbis;
    if (d.size() >= body + 8 && d[body] == 'O' && d[body + 1] == 'p' && d[body + 2] == 'u' && d[body + 3] == 's' && d[body + 4] == 'H' && d[body + 5] == 'e' && d[body + 6] == 'a' && d[body + 7] == 'd')
      return AudioFileFormat::Opus;
    if (d.size() >= body + 8 && d[body] == 'S' && d[body + 1] == 'p' && d[body + 2] == 'e' && d[body + 3] == 'e' && d[body + 4] == 'x' && d[body + 5] == ' ' && d[body + 6] == ' ' && d[body + 7] == ' ')
      return AudioFileFormat::Speex;
  }
  return AudioFileFormat::Unknown;
}

bool AudioData::create(const audio::StreamFormat& format, uint64_t frames) {
  clear();
  if (!format.valid() || format.type != audio::SampleType::S16 || frames == 0 || frames > (uint64_t{1} << 31)) return false;
  samples_ = allocate_view<int16_t>(allocator_, frames * format.channels, 16);
  if (samples_.empty()) return false;
  format_ = format;
  frames_ = frames;
  source_ = audio::MemoryPcmSource(bytes(), format_);
  return true;
}

void AudioData::clear() {
  release_view(allocator_, samples_);
  frames_ = 0;
  source_ = audio::MemoryPcmSource(ConstByteView(), audio::StreamFormat());
}

}  // namespace media
