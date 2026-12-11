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

// The binary resources of an XPS page: images, with the resolution their files give (an ImageBrush's Viewbox is in 1/96 inch of the image,
// so a 300 dpi picture is smaller than a 96 dpi one of as many pixels), and fonts, which an XPS producer may obfuscate (ECMA-388 section
// 9.1.7.3: the first 32 bytes XORed with the GUID that names the part).
#pragma once
#include "Document/Xps/XpsTypes.hpp"
#include "Utility/ArrayView.hpp"

namespace media {
class Image;
}

namespace document::xps {

// Decodes a PNG, JPEG or TIFF image and reads its resolution (pHYs, the JFIF density, TIFF's XResolution / YResolution; 96 dpi when the
// file does not say). JPEG XR (HD Photo: `content_type` image/vnd.ms-photo, or bytes that start the way a JPEG XR file does) is refused
// with UnsupportedImage: no decoder of it exists on this system.
[[nodiscard]] Status decode_xps_image(ConstByteView data, StringView content_type, media::Image* out, double* dpi_x, double* dpi_y);
// The resolution alone (false when the file does not give one).
bool image_resolution(ConstByteView data, double* dpi_x, double* dpi_y);

// Undoes the obfuscation of a font part named "/Resources/<GUID>.odttf" (or with the GUID in braces). False if the name holds no GUID or
// the font is shorter than 32 bytes. The XOR is its own inverse: a producer obfuscates with the same call.
[[nodiscard]] bool deobfuscate_font(StringView part_name, ByteView font);

}  // namespace document::xps
