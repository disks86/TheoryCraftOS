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

// WavPack lossless audio (WavPack is BSD-licensed and has no royalty requirements). Decodes WavPack 4/5 blocks with 8, 16, 24
// or 32-bit integer samples, mono or stereo (including false stereo), all integer decorrelation terms and entropy coding,
// int32 extra bits, and skips trailing tags such as APEv2. Hybrid lossy blocks, floating-point blocks, DSD and surround
// blocks are refused. Encodes 16-bit mono or stereo AudioData as lossless blocks with one zero-weight decorrelation term
// (the format's entropy coder still compresses the samples); files decode with this decoder, the reference WavPack
// decoders and ffmpeg.
#pragma once
#include "Media/AudioCodecs.hpp"

namespace media {

bool looks_like_wavpack(ConstByteView data);
// Decodes the first mono or stereo sound in `data` to 16-bit samples (wider and narrower samples are converted).
bool decode_wavpack(ConstByteView data, AudioData* out);
// Encodes 16-bit mono or stereo AudioData as a lossless .wv file.
bool encode_wavpack(const AudioData& audio, ByteBuffer* out);

}  // namespace media
