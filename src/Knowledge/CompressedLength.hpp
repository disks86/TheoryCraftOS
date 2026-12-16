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

// Compressed data inside a larger file whose end is not written down anywhere: a ZIM cluster says where it starts and how it is compressed, and no more. The
// frames are walked block by block with small reads, without decompressing anything, so that exactly the right bytes can then be read in one go.
#pragma once
#include <stdint.h>
#include "Media/ByteSource.hpp"

namespace knowledge {

// How many bytes the Zstandard frame that starts at `offset` takes, its header and checksum included. False if it is damaged or longer than `limit`.
[[nodiscard]] bool zstd_frame_length(media::IByteSource& source, uint64_t offset, uint64_t limit, uint64_t* length);
// The same for an .xz stream: header, blocks, index and footer.
[[nodiscard]] bool xz_stream_length(media::IByteSource& source, uint64_t offset, uint64_t limit, uint64_t* length);

}  // namespace knowledge
