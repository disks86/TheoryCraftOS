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

// The pictures an RDP server sends in bitmap updates and pointer updates, decoded into 0xAARRGGBB pixels, top row first:
//  - uncompressed bitmap data (MS-RDPBCGR 2.2.9.1.1.3.1.2.2: bottom-up rows, each padded to a multiple of 4 bytes);
//  - interleaved RLE (MS-RDPBCGR 2.2.9.1.1.3.1.2.4, 3.1.9: the RDP 4.0/5.0 bitmap compression, 8, 15, 16 and 24 bits per pixel; bottom-up);
//  - planar (MS-RDPEGDI 2.2.2.5.1, 3.1.9: the RDP 6.0 bitmap codec for 24 and 32 bits per pixel, with RLE, colour loss and chroma
//    subsampling; bottom-up as bitmap updates carry it);
//  - pointer shapes (MS-RDPBCGR 2.2.9.1.1.4.4 TS_COLORPOINTERATTRIBUTE, 2.2.9.1.1.4.5 TS_POINTERATTRIBUTE, 2.2.9.1.1.4.6
//    TS_LARGEPOINTERATTRIBUTE: an XOR mask of 1, 4, 8, 16, 24 or 32 bits per pixel and a 1-bit AND mask, both bottom-up with rows padded to
//    2 bytes).
// Pixels of 15 and 16 bits are 5-5-5 and 5-6-5 RGB (little-endian words), 24 bits are B, G, R bytes, 32 bits are B, G, R, x bytes; 8 bits index
// `palette` (256 entries of 0xFFRRGGBB, as the server's palette update set it). Every decoder checks its input against the sizes given and
// fails rather than read or write past them.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"

namespace network::remote::rdp {

// `out` holds width * height pixels. False if `bpp` is not 8, 15, 16, 24 or 32, the palette is missing for 8 bits, or `src` is too short.
[[nodiscard]] bool decode_uncompressed(ConstByteView src, uint32_t width, uint32_t height, uint32_t bpp, const uint32_t* palette, ArrayView<uint32_t> out);
// Interleaved RLE of 8, 15, 16 or 24 bits per pixel. False if the data is not valid or does not make exactly width x height pixels (a
// shorter picture leaves the rest of `out` black). `scratch` is for the working rows.
[[nodiscard]] bool decode_interleaved(ConstByteView src, uint32_t width, uint32_t height, uint32_t bpp, const uint32_t* palette, ArrayView<uint32_t> out,
                                      allocators::IAllocator& scratch);
// The planar codec (the bitmap's bpp is 24 or 32: what the header's flags say is used, the alpha plane only where it is sent). False if the
// data is not valid. `top_down`: the planes' first line is the picture's top one (the graphics pipeline's planar pictures), not its bottom one.
[[nodiscard]] bool decode_planar(ConstByteView src, uint32_t width, uint32_t height, ArrayView<uint32_t> out, allocators::IAllocator& scratch,
                                 bool top_down = false);

// A pointer shape into `out` (width * height pixels of 0xAARRGGBB). Where the AND bit is 1 and the XOR colour is not black the screen's
// colour is inverted, which a picture cannot show: those pixels become black with a white outline (as Windows draws an inverting pointer on a
// screen that cannot), so that an I-beam stays visible on every background. A 32-bit XOR mask with alpha (TS_LARGEPOINTERATTRIBUTE, or a
// colour pointer whose AND mask is empty) uses its alpha. False if a mask is too short or `xor_bpp` is not 1, 4, 8, 16, 24 or 32.
[[nodiscard]] bool decode_pointer(uint32_t xor_bpp, uint32_t width, uint32_t height, ConstByteView xor_mask, ConstByteView and_mask, const uint32_t* palette,
                                  ArrayView<uint32_t> out);

}  // namespace network::remote::rdp
