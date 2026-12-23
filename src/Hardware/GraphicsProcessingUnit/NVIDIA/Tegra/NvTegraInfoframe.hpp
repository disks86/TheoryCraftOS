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

// Infoframes as the HDMI block (Tegra20-124) and the SOR load them (docs/Hardware/Nvidia/Tegra.md 12.8 step 10, 12.10): the packed frame (type, version,
// length, checksum, data) and its register words: a header word, then 7-byte subpacks as a low word (bytes 0..3) and a high word (bytes 4..6).
//
//   const NvTegraInfoframe avi = avi_infoframe(mode, 0);
//   write(header_register, infoframe_header_word(avi));
//   for (uint32_t k = 0; k < infoframe_subpacks(avi); ++k) { write(header + 1 + 2k, infoframe_subpack_low(avi, k)); write(header + 2 + 2k, high); }
//
// The AVI frame comes from the shared builder (`AMD/HdmiInfoframe.hpp`, Hdmi::avi_infoframe); the audio and the HDMI vendor-specific (stereo) frames are
// built here per CTA-861 and HDMI 1.4, as the reference builds them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kInfoframeMaxData = 27;   // a generic packet: 4 subpacks of 7 bytes, less the checksum byte

// A packed infoframe: bytes 0..2 the header (type, version, length), byte 3 the checksum (the sum of every byte is 0 mod 256), then `length` data bytes.
struct NvTegraInfoframe {
  uint8_t bytes[4 + kInfoframeMaxData] = {};
  uint32_t size = 0;   // 4 + length
};

// The frame of `type`/`version` with `data` as its payload and the checksum filled in. Empty when the payload is longer than kInfoframeMaxData.
[[nodiscard]] Optional<NvTegraInfoframe> make_infoframe(uint8_t type, uint8_t version, ConstByteView data);
// Whether the frame's bytes sum to 0 (mod 256).
bool infoframe_checksum_ok(const NvTegraInfoframe& frame);

// 12.10: TYPE | VERSION << 8 | LENGTH << 16.
uint32_t infoframe_header_word(const NvTegraInfoframe& frame);
// The number of 7-byte subpacks the payload (from byte 3, the checksum) fills.
uint32_t infoframe_subpacks(const NvTegraInfoframe& frame);
// Subpack k: bytes 3 + 7k .. 3 + 7k + 3 as a little-endian word, and bytes 3 + 7k + 4 .. + 6 (top byte 0). Bytes past the frame read 0.
uint32_t infoframe_subpack_low(const NvTegraInfoframe& frame, uint32_t k);
uint32_t infoframe_subpack_high(const NvTegraInfoframe& frame, uint32_t k);

// The AVI infoframe of `mode` (type 0x82, version 2, length 13) through the shared builder; `picture_aspect` 0 takes the CEA mode's, 1 4:3, 2 16:9.
NvTegraInfoframe avi_infoframe(const NvTegraMode& mode, uint8_t picture_aspect);
// The audio infoframe (type 0x84, version 1, length 10): CC = channels - 1 (0, "refer to the stream header", when `channels` is 0), coding type, sample
// rate and size "refer to the stream header", channel allocation 0, as the reference sends it.
NvTegraInfoframe audio_infoframe(uint32_t channels);
// The HDMI vendor-specific infoframe for a frame-packing stereo mode (type 0x81, version 1, length 5): the HDMI OUI 0x000c03, HDMI_Video_Format 3D
// (0x40), 3D_Structure frame packing (0).
NvTegraInfoframe stereo_vendor_infoframe();

}  // namespace hardware::nv_tegra
