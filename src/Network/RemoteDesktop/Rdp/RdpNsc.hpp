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

// The NSCodec decoder (MS-RDPNSC): an NSCODEC_BITMAP_STREAM (2.2.1) of four planes (luma Y, orange chroma Co, green chroma Cg, alpha),
// each raw, run-length coded (3.1.8.1.1: a byte repeated twice starts a run, the last four bytes are raw) or, at size 0, all 0xFF; the
// chroma planes reduced by ColorLossLevel (1 to 7: their values shifted right by it) and, with ChromaSubsamplingLevel, to half the width
// and height (the luma plane's rows then a multiple of 8 wide). YCoCg to RGB (3.1.8.2): R = Y + Co - Cg, G = Y + Cg, B = Y - Co - Cg.
// The picture is top-down. The desktop is opaque, so the alpha plane is checked but not kept (the pixels are 0xFFRRGGBB).
#pragma once
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace network::remote::rdp {

enum class NscStatus : uint8_t { Ok, Corrupt, OutOfMemory };

// Decodes `stream`, a width x height picture, into `out` (width * height pixels, row after row); `scratch` holds the planes.
[[nodiscard]] NscStatus nsc_decode(ConstByteView stream, uint32_t width, uint32_t height, List<uint8_t>& scratch, ArrayView<uint32_t> out);

// NSCodec's run-length coding of one plane: `in` to exactly `out.size()` bytes. False if it does not fit or comes short.
[[nodiscard]] bool nsc_rle_decode(ConstByteView in, ArrayView<uint8_t> out);

}  // namespace network::remote::rdp
