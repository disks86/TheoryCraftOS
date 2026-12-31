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

// QOA (Quite OK Audio): a fixed-rate lossy codec that packs 20 samples into 8 bytes with a 4-tap sign-sign LMS predictor.
// The format is openly specified and its reference implementation is MIT licensed (qoaformat.org).
bool looks_like_qoa(ConstByteView data);
// Decodes a complete .qoa file. Mono files stay mono; multi-channel files keep the first two channels. The frame headers,
// frame sizes, sample rates and sample count are checked against the file header.
bool decode_qoa(ConstByteView data, AudioData* out);
// Encodes 16-bit mono or stereo audio into a standard .qoa file at 3.2 bits per sample. The sample rate must fit in 24 bits.
bool encode_qoa(const AudioData& audio, ByteBuffer* out);

}  // namespace media
