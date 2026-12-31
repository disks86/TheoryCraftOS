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

#pragma once
#include "Media/AudioData.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

// Audio decoders and encoders in software. Decoders replace the contents of the AudioData and return false (leaving it
// empty) for anything they cannot decode; they never read outside `data`.
//
//   WAV   decode: PCM 8/16/24/32-bit, IEEE float 32/64, A-law, mu-law, IMA ADPCM, Microsoft ADPCM (also in WAVE_FORMAT_EXTENSIBLE).
//         encode: 16-bit PCM.
//   AIFF  decode: AIFF and AIFF-C with PCM 8/16/24/32-bit (big or little endian), float, A-law, mu-law. encode: 16-bit PCM.
//   AU    decode: PCM 8/16/24/32-bit, float 32/64, A-law, mu-law. encode: 16-bit PCM.
//   FLAC  decode: all of the format (1-8 channels, 4-32 bits, fixed and LPC predictors, all stereo modes, CRC-checked), native
//         and in Ogg. encode: fixed predictors with Rice coding, adaptive stereo, 16-bit; native and in Ogg (RFC 5334).
//   ALAC  decode: 8-32-bit mono/stereo/up to 8 channels (to 16-bit), in CAF or M4A/M4A. encode: 16-bit mono or stereo in M4A.
//   WavPack  decode: lossless 8/16/24/32-bit mono or stereo, false stereo and extra bits. encode: lossless 16-bit mono or stereo.
//   TTA   decode: TTA1 8/16/24/32-bit mono or stereo. encode: lossless 16-bit mono or stereo.
//   QOA   decode/encode: the open fixed-rate lossy codec (mono or stereo, 16-bit output/input).
//   CAF   decode: PCM (8/16/24/32-bit, float, A-law, mu-law) and ALAC. encode: 16-bit PCM.
//   Speex decode: Ogg Speex narrowband (8 kHz), wideband (16 kHz) and ultra-wideband (32 kHz), mono or stereo, trimmed to the last
//         granule position. encode: Ogg Speex at 8/16/32 kHz (the input is resampled to the mode rate); mono or stereo.
//   MPEG audio  decode: Layer III (MP3), Layer II (MP2) and Layer I, MPEG-1, 2 and 2.5, mono and stereo.
//         encode MP3: Layer III, MPEG-1 (2 granules of 1152 samples a frame) and MPEG-2/2.5 (1 granule of 576), mono or stereo, constant
//         bitrate, standard sample rates 8000-48000 Hz; long blocks only (see Mp3Encoder.cpp).
//   Ogg Opus    decode: SILK, CELT and hybrid, mono and stereo, 48 kHz (see OpusInternal.hpp). encode: CELT-only 20 ms frames, mono
//         or stereo, always decoded at 48 kHz (see OpusEncoder.cpp).
//   Ogg Vorbis  decode: floor 1 streams (all current encoders), mono and stereo (more channels keep the front pair). encode: fixed 256-sample
//         blocks, floor 1, scalar residue, mono or stereo (see VorbisEncoder.cpp).
//   MIDI files are not decoded here: they are played by a synthesizer (see Midi/MidiStream.hpp and open_audio_stream()).
//   AAC   decode: AAC-LC in ADTS and in MP4 (see decode_aac()). encode: AAC-LC to ADTS, mono or stereo (see AacEncoder.cpp).
//   WebM / Matroska  decode: the first Opus (mono, stereo) or Vorbis track, through Ogg (see Audio/WebmAudio.cpp).
// Not provided: surround Opus.
bool decode_wav(ConstByteView data, AudioData* out);
bool encode_wav(const AudioData& audio, ByteBuffer* out);
bool decode_aiff(ConstByteView data, AudioData* out);
bool encode_aiff(const AudioData& audio, ByteBuffer* out);
bool decode_au(ConstByteView data, AudioData* out);
bool encode_au(const AudioData& audio, ByteBuffer* out);
bool decode_flac(ConstByteView data, AudioData* out);
bool encode_flac(const AudioData& audio, ByteBuffer* out);
bool decode_vorbis(ConstByteView data, AudioData* out);
// Ogg Vorbis I, any sample rate the stream format allows, mono or stereo. The decoded sound has the same frame count and sample rate.
bool encode_vorbis(const AudioData& audio, ByteBuffer* out);
bool decode_opus(ConstByteView data, AudioData* out);  // an Ogg Opus file (mono or stereo), at 48 kHz
// Ogg Opus at `bitrate_bps` on average (0 picks a default). The sound is always 48 kHz, so other rates are resampled; the decoded sound
// has the same length as that resampled input.
bool encode_opus(const AudioData& audio, uint32_t bitrate_bps, ByteBuffer* out);
bool decode_mp3(ConstByteView data, AudioData* out);
// MPEG Layer III at `bitrate_bps` (0 picks a default; rounded to a valid MP3 bitrate). Standard rates 8000-48000 Hz only, mono or stereo.
// The decoded sound has the encoder delay and padding of the last frame (up to about one frame more than the input).
bool encode_mp3(const AudioData& audio, uint32_t bitrate_bps, ByteBuffer* out);
bool decode_aac(ConstByteView data, AudioData* out);  // an ADTS stream (.aac)
bool looks_like_adts(ConstByteView data);
// AAC-LC at `bitrate_bps` on average (0 picks a default for the rate and channel count), as an ADTS stream. The decoded sound starts 1024
// frames after the original: that is the transform delay of the format. Mono or stereo at one of the standard's 13 sampling rates.
bool encode_aac(const AudioData& audio, uint32_t bitrate_bps, ByteBuffer* out);
bool decode_webm_audio(ConstByteView data, AudioData* out);  // the first Opus or Vorbis track of a WebM / Matroska file
bool decode_mp4_audio(ConstByteView data, AudioData* out);  // the first audio track of an MP4/M4A/MOV file: AAC-LC, MP3 or ALAC
bool decode_ogg_flac(ConstByteView data, AudioData* out);  // FLAC in Ogg (RFC 5334)
bool encode_ogg_flac(const AudioData& audio, ByteBuffer* out);
bool decode_caf(ConstByteView data, AudioData* out);
bool encode_caf(const AudioData& audio, ByteBuffer* out);
bool decode_wavpack(ConstByteView data, AudioData* out);
bool encode_wavpack(const AudioData& audio, ByteBuffer* out);
bool decode_tta(ConstByteView data, AudioData* out);
bool encode_tta(const AudioData& audio, ByteBuffer* out);
bool decode_qoa(ConstByteView data, AudioData* out);
bool encode_qoa(const AudioData& audio, ByteBuffer* out);
bool decode_speex(ConstByteView data, AudioData* out);  // an Ogg Speex file
bool encode_speex(const AudioData& audio, ByteBuffer* out);
bool encode_alac_m4a(const AudioData& audio, ByteBuffer* out);  // one ALAC track in an M4A (MP4) file

constexpr uint32_t kEncodableAudioFormats = 0x1F4FE;  // WAV, AIFF, AU, FLAC, Vorbis, MP3, AAC, Opus, WavPack, TTA, QOA, CAF, Speex


bool decode_audio(ConstByteView data, AudioData* out, AudioFileFormat* detected = nullptr);
bool encode_audio(const AudioData& audio, AudioFileFormat format, ByteBuffer* out);

// Sample conversions the decoders share.
int16_t decode_mulaw(uint8_t v);
int16_t decode_alaw(uint8_t v);

}  // namespace media
