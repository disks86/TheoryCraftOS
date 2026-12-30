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

// The JPEG file reader of the Gen7 JPEG session (status file I2; Video companion section 6; ITU T.81 for the syntax).
//
// gen7_parse_jpeg() walks the markers of one JPEG file (one Motion JPEG packet) and says whether the MFX engine can decode it, and
// with what: the frame, the sampling as a JPEG_PIC_STATE input format, the two Huffman table pairs the engine holds (ID 0 for the
// luma component, ID 1 for both chroma components: section 1's "0 luma, 1 chroma"), the quantiser table of each component in the
// zigzag order the DQT sends it (QM type = component index), the scan's entropy-coded bytes and the restart interval in force.
// It never reads outside the view and allocates nothing.
//
// What the engine is given (everything else is Unsupported, and the session decodes it on the CPU):
//  - baseline sequential DCT (SOF0), 8-bit samples, 8-bit quantiser tables, Huffman coding;
//  - one component (4:0:0), or three in one interleaved scan with the samplings whose planar surface the documents give
//    (PLANAR_420_8, PLANAR_422_8, PLANAR_411_8): 4:2:0 (Y 2x2), 4:2:2 horizontal with 2 or 4 luma blocks (Y 2x1, or Y 2x2 with the
//    chroma 1x2), 4:1:1 (Y 4x1), the chroma components sampled alike. 4:4:4 has no planar surface format in the MediaCommands
//    companion, and the plane layout of the 4:2:2 vertical inputs is not settled by the Video companion (both open gaps);
//  - Cb and Cr using equal Huffman tables (the engine has one chroma pair); the DC tables with codes of at most 12 bits and at most
//    12 values, the AC tables with at most 162 values (JPEG_HUFF_TABLE_STATE's room);
//  - pictures up to 4096 x 4096 (rule 6), the height given in the frame header (no DNL), exactly one scan.
// A file without DHT segments takes the tables of T.81 Annex K.3 (the AVI Motion JPEG convention, as the CPU decoder does).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mfx.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

enum class Gen7JpegParse : uint8_t {
  Ok = 0,
  Truncated,     // the file ends before its end-of-image marker (or inside a segment)
  Malformed,     // a segment that breaks T.81 (lengths, table IDs, sampling factors, code spaces, a scan before a frame)
  Unsupported,   // valid, but not something the engine is given (refusal() says what)
};

enum class Gen7JpegRefusal : uint8_t {
  None = 0,
  NotBaseline,        // extended, progressive, lossless, hierarchical or arithmetic-coded
  Precision,          // samples other than 8 bits
  QuantPrecision,     // 16-bit quantiser tables
  Components,         // two or four components
  Sampling,           // a sampling without a documented planar surface, or chroma components sampled differently
  Size,               // beyond 4096 x 4096
  NumberOfLines,      // the height comes later in a DNL segment
  Scans,              // not one interleaved scan of every component
  TableSlots,         // Cb and Cr with different tables, or a table JPEG_HUFF_TABLE_STATE cannot hold
};
const char* gen7_jpeg_parse_name(Gen7JpegParse result);
const char* gen7_jpeg_refusal_name(Gen7JpegRefusal refusal);

inline constexpr uint32_t kJpegMaxComponents = 3;

struct Gen7JpegComponent {
  uint8_t id = 0, h = 1, v = 1, quant = 0;
};

struct Gen7JpegPicture {
  uint32_t width = 0, height = 0;
  uint32_t component_count = 0;
  Gen7JpegComponent components[kJpegMaxComponents];
  JpegSampling sampling = JpegSampling::Yuv400;
  uint32_t max_h = 1, max_v = 1;
  // What the engine is given (valid after Ok).
  uint8_t quant[kJpegMaxComponents][64] = {};   // per component, zigzag order
  JpegHuffmanTable huffman[2];                  // ID 0 the luma pair, ID 1 the chroma pair (unused for 4:0:0)
  uint32_t restart_interval = 0;
  uint32_t scan_offset = 0, scan_size = 0;      // the scan's entropy-coded bytes (restart markers included) in the file
  uint32_t mcus_x = 0, mcus_y = 0;              // the scan's MCU grid (4:0:0: blocks)
  uint32_t mcu_count() const { return mcus_x * mcus_y; }
  Gen7JpegRefusal refusal = Gen7JpegRefusal::None;
};

[[nodiscard]] Gen7JpegParse gen7_parse_jpeg(ConstByteView file, Gen7JpegPicture* out);

// The planar surface the engine writes a picture into (section 6 step 1, rules 4 to 6): three Y-tiled planes one below the other at
// whole tile rows (32 lines) with the luma pitch, each large enough for both the MCU grid and JPEG_PIC_STATE's frame size in blocks
// (step 4 rounds some sizes past the grid). 4:0:0 has the luma plane only.
struct Gen7JpegLayout {
  uint32_t width = 0, height = 0;                 // the luma plane, pixels (SURFACE_STATE's size)
  uint32_t chroma_width = 0, chroma_height = 0;   // each chroma plane
  uint32_t pitch = 0;
  uint32_t cb_row = 0, cr_row = 0;                // 0 for 4:0:0
  uint32_t format = mfx::kFormatMonochrome;
  uint64_t bytes = 0;
};
[[nodiscard]] bool gen7_jpeg_layout(const Gen7JpegPicture& picture, Gen7JpegLayout* out);
MfxSurface gen7_jpeg_surface(const Gen7JpegLayout& layout, uint32_t address);

}  // namespace hardware::intel_gen7
