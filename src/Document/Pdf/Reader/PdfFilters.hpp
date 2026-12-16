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

// The filters of PDF streams that give bytes (ISO 32000-1, 7.4): ASCIIHexDecode, ASCII85Decode, RunLengthDecode, LZWDecode and FlateDecode with their
// predictors. The filters that give pictures have files of their own (CcittFax.hpp, Jbig2.hpp, JpegTwoThousand.hpp, and the JPEG decoder of the video codecs).
//
// A damaged stream gives what could be decoded before the damage: every function returns false only if memory ran out.
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace document::pdf {

// A stream is never decoded to more than this: a few kilobytes of deflate data can ask for gigabytes.
constexpr uint64_t kMaxDecodedBytes = 256ull << 20;

struct PredictorParameters {
  int64_t predictor = 1, colors = 1, bits = 8, columns = 1;
};

// Each appends to `out`, which holds nothing else.
[[nodiscard]] bool decode_ascii_hex(ConstByteView in, ByteBuffer* out);
[[nodiscard]] bool decode_ascii85(ConstByteView in, ByteBuffer* out);
[[nodiscard]] bool decode_run_length(ConstByteView in, ByteBuffer* out);
[[nodiscard]] bool decode_lzw(ConstByteView in, bool early_change, ByteBuffer* out);
[[nodiscard]] bool decode_flate(ConstByteView in, ByteBuffer* out);
// Undoes the TIFF predictor (2) or PNG's (10 and up), in place. Nothing for any other, or for a row size that makes no sense.
void undo_predictor(const PredictorParameters& parameters, ByteBuffer* data);

}  // namespace document::pdf
