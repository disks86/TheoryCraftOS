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

// True Audio (TTA1), a free lossless audio format: 8/16/24/32-bit samples in mono or stereo. The decoder checks the
// header, seek table and frame CRCs, and reads the standard two-parameter Rice code, the adaptive filter and the
// fixed predictor. The encoder writes 16-bit mono or stereo AudioData.
bool looks_like_tta(ConstByteView data);
bool decode_tta(ConstByteView data, AudioData* out);
bool encode_tta(const AudioData& audio, ByteBuffer* out);

}  // namespace media
