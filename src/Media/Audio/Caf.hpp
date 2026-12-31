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

// Apple Core Audio Format (CAF): PCM (8/16/24/32-bit integer, 32/64-bit float, A-law, mu-law) and ALAC packets.
// Writes 16-bit little-endian PCM.
#pragma once
#include "Media/AudioData.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

bool looks_like_caf(ConstByteView data);
bool decode_caf(ConstByteView data, AudioData* out);
bool encode_caf(const AudioData& audio, ByteBuffer* out);

}  // namespace media
