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
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace media {

// Decompresses a Brotli stream (RFC 7932: what WOFF2 fonts and the HTTP content coding "br" hold), appending to `out`. False if the data is corrupt, ends early, or would
// grow past `max_output` bytes (a guard against decompression bombs), or memory ran out: `out` is then as it was. `consumed` (optional) gets the input bytes used.
// The "large window" extension of the reference implementation is not part of the format and is refused.
[[nodiscard]] bool brotli_decompress(ConstByteView in, ByteBuffer* out, uint64_t max_output, uint64_t* consumed = nullptr);

}  // namespace media
