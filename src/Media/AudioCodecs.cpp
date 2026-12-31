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

#include "Media/AudioCodecs.hpp"

namespace media {

bool decode_audio(ConstByteView data, AudioData* out, AudioFileFormat* detected) {
  const AudioFileFormat format = detect_audio_format(data);
  if (detected) *detected = format;
  switch (format) {
    case AudioFileFormat::Wav: return decode_wav(data, out);
    case AudioFileFormat::Aiff: return decode_aiff(data, out);
    case AudioFileFormat::Au: return decode_au(data, out);
    case AudioFileFormat::Flac: return (data.size() >= 4 && data[0] == 'O' && data[1] == 'g' && data[2] == 'g' && data[3] == 'S') ? decode_ogg_flac(data, out) : decode_flac(data, out);
    case AudioFileFormat::Vorbis: return decode_vorbis(data, out);
    case AudioFileFormat::Opus: return decode_opus(data, out);
    case AudioFileFormat::Mp3: return decode_mp3(data, out);
    case AudioFileFormat::Aac: return decode_aac(data, out);
    case AudioFileFormat::Mp4: return decode_mp4_audio(data, out);
    case AudioFileFormat::Webm: return decode_webm_audio(data, out);
    case AudioFileFormat::WavPack: return decode_wavpack(data, out);
    case AudioFileFormat::Tta: return decode_tta(data, out);
    case AudioFileFormat::Qoa: return decode_qoa(data, out);
    case AudioFileFormat::Caf: return decode_caf(data, out);
    case AudioFileFormat::Speex: return decode_speex(data, out);
    case AudioFileFormat::Midi:   // not a recording: it is played by synthesizing (see Midi/MidiStream.hpp)
    case AudioFileFormat::Unknown: break;
  }
  out->clear();
  return false;
}

bool encode_audio(const AudioData& audio, AudioFileFormat format, ByteBuffer* out) {
  switch (format) {
    case AudioFileFormat::Wav: return encode_wav(audio, out);
    case AudioFileFormat::Aiff: return encode_aiff(audio, out);
    case AudioFileFormat::Au: return encode_au(audio, out);
    case AudioFileFormat::Flac: return encode_flac(audio, out);
    case AudioFileFormat::Aac: return encode_aac(audio, 0, out);
    case AudioFileFormat::Vorbis: return encode_vorbis(audio, out);
    case AudioFileFormat::Opus: return encode_opus(audio, 0, out);
    case AudioFileFormat::Mp3: return encode_mp3(audio, 0, out);
    case AudioFileFormat::WavPack: return encode_wavpack(audio, out);
    case AudioFileFormat::Tta: return encode_tta(audio, out);
    case AudioFileFormat::Qoa: return encode_qoa(audio, out);
    case AudioFileFormat::Caf: return encode_caf(audio, out);
    case AudioFileFormat::Speex: return encode_speex(audio, out);
    case AudioFileFormat::Midi:
    case AudioFileFormat::Mp4:
    case AudioFileFormat::Webm: break;  // not a sound codec of their own (containers, or played by a synthesizer)
    case AudioFileFormat::Unknown: break;
  }
  out->clear();
  return false;
}

}  // namespace media
