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

// Hardware cursors and output LUTs of the NV50+ heads (docs/Hardware/Nvidia/DisplayEvo.md 9.2, 9.3, 12.2.2 `curs` and `olut`, 12.1.7):
// the core channel's cursor and LUT methods for every head method layout (507d, 827d, 907d, 917d, c37d, c57d, ca7d, with the GB202
// physical address methods), the cursor channel's position writes (EVO 507a to 917a, NVDisplay c37a on), the LUT tables in VRAM for each
// class (11-bit, 14-bit + 0x6000, the c57d 16-bit table with its header and the 256-to-1024 expansion, the c57d identity), the double
// buffering of 9.3, and the NV04/NV11 cursor pixel conversions of 12.1.7.
//
// Locking: the encoders and table builders are pure; NvEvoLutBuffers is a plain value owned by the head's state, which its owner serializes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_evo {

// Where a cursor image, LUT or notifier is (9.1, 6.5): a ctxdma handle and a byte offset in it before GB202; on GB202 (no ctxdmas) a
// physical address with the TARGET of the SURFACE_ADDRESS methods.
namespace surface_target {
inline constexpr uint8_t kIova = 0, kVram = 1, kPci = 2, kPciCoherent = 3;
}
struct NvEvoSurfaceRef {
  uint32_t ctxdma = 0;                        // before GB202: the handle (the VRAM ctxdma 0xf0000001 for cursors and LUTs)
  uint64_t offset = 0;                        // byte offset in the ctxdma, or the GB202 address
  uint8_t target = surface_target::kVram;     // GB202 only
};
inline constexpr uint32_t kNvEvoVramCtxDma = 0xf0000001u;

// ---- Cursor (9.2) ----

// The largest cursor (width = height) a head can show: 64 on 507d to 907d, 128 on Kepler (GK104, GK110: images must sit in 4 KiB pages,
// so 256x256 is not used, 9.2), 256 from GM107 and on NVDisplay. 0 on NV04 (see nv_evo_nv04_cursor_* for its conversions).
uint32_t nv_evo_cursor_max_size(const NvEvoChip& chip);

struct NvEvoCursor {
  bool enable = false;     // false: CONTROL_CURSOR ENABLE 0 (and on 827d on the cursor ctxdma 0)
  uint32_t size = 64;      // 32, 64, 128 or 256 pixels square, packed (pitch = size * 4 for A8R8G8B8)
  bool a1r5g5b5 = false;   // the class's A1R5G5B5 code instead of A8R8G8B8 (9.2's format; every class defines both)
  NvEvoSurfaceRef image;   // 256-byte aligned (offset >> 8); GB202: 16-byte aligned address
};
// `curs` (12.2.2): CONTROL_CURSOR (enable, format, size, hot spot 0, alpha blend on EVO, de-gamma none on c37d), on NVDisplay
// CONTROL_CURSOR_COMPOSITION (K1 0xff, cursor factor K1, viewport factor -K1 x source alpha, blend), the cursor ctxdma (827d on, NVDisplay
// index 0) and OFFSET_CURSOR (offset >> 8; index 0 from 917d), or the GB202 SURFACE_ADDRESS_HI/LO_CURSOR(0). BadArgument for a head the
// class lacks, a size that is not 32/64/128/256 or above nv_evo_cursor_max_size, an unaligned or unreachable image; Unsupported on NV04.
[[nodiscard]] NvEvoStatus nv_evo_head_cursor(const NvEvoChip& chip, uint32_t head, const NvEvoCursor& cursor, NvEvoMethodList& out);

// The cursor channel's position (9.2): SET_CURSOR_HOT_SPOT_POINT_OUT (signed X 15:0, Y 31:16; index 0 on 917a and NVDisplay), then UPDATE
// (EVO: 0, no core interlock; NVDisplay: 1), written through the PIO channel. The hot spot is the caller's: subtract it from the pointer.
// BadArgument for a position outside -32768..32767 or a head without a cursor channel; a PIO failure (FREE timeout) is passed up.
struct NvEvoPioMethod {
  uint32_t method = 0;
  uint32_t data = 0;
};
[[nodiscard]] NvEvoStatus nv_evo_cursor_position_methods(const NvEvoChip& chip, int32_t x, int32_t y, NvEvoPioMethod (&out)[2]);
[[nodiscard]] NvEvoStatus nv_evo_cursor_move(NvEvoEngine& engine, const NvEvoChip& chip, uint32_t head, int32_t x, int32_t y);

// NV04 and NV10 cursor pixels are A1R5G5B5 (12.1.7): alpha bit 15 from bit 31, red 14:10, green 9:5, blue 4:0 from the top 5 bits.
constexpr uint16_t nv_evo_nv04_cursor_pixel(uint32_t argb) {
  return static_cast<uint16_t>(((argb & 0x80000000u) >> 16) | ((argb >> 19 & 0x1fu) << 10) | ((argb >> 11 & 0x1fu) << 5) | (argb >> 3 & 0x1fu));
}
// NV11 and later take 32-bit ARGB; a partly transparent alpha (0 < a < 255) is stored as a + 1 (12.1.7). `swap` byte-swaps the result
// (NV11 on a big-endian host).
constexpr uint32_t nv_evo_nv11_cursor_pixel(uint32_t argb, bool swap) {
  const uint32_t a = argb >> 24;
  const uint32_t partial = static_cast<uint32_t>(a - 1u < 254u);   // 0 < a < 255, as one unsigned compare
  const uint32_t pixel = argb + (partial << 24);
  return swap ? __builtin_bswap32(pixel) : pixel;
}
// Converts a whole image (`argb` and `out` of the same length). BadArgument when the lengths differ.
[[nodiscard]] NvEvoStatus nv_evo_nv04_cursor_convert(ArrayView<const uint32_t> argb, ArrayView<uint16_t> out);
[[nodiscard]] NvEvoStatus nv_evo_nv11_cursor_convert(ArrayView<const uint32_t> argb, bool swap, ArrayView<uint32_t> out);

// ---- LUTs (9.3) ----

// One gamma entry as the caller gives it: 16-bit red, green, blue (0 to 0xffff full range).
struct NvEvoGammaEntry {
  uint16_t red = 0, green = 0, blue = 0;
};

// The LUT a head uses on this class: entries (without the repeated last one) and table bytes in VRAM (8 bytes an entry, plus the 32-byte
// header on c57d on). `entries` is 256 on 507d/827d and for 256-entry tables on 907d to c37d, 1024 for 1024-entry tables there and always
// on c57d on (9.3).
struct NvEvoLutShape {
  uint32_t entries = 0;
  uint32_t bytes = 0;
};
// The shape for a gamma table of `gamma_entries` (0 = identity, 256 or 1024). BadArgument for another count, a 1024-entry table on
// 507d/827d, an identity on a class before c57d (they disable the LUT instead); Unsupported on NV04.
[[nodiscard]] NvEvoStatus nv_evo_lut_shape(const NvEvoChip& chip, uint32_t gamma_entries, NvEvoLutShape& out);
// Writes the table for `gamma` (empty: the c57d identity) into `out` (at least shape.bytes; the 8-byte entries are little-endian words:
// red at +0, green +2, blue +4, +6 zero). Values: 507d/827d the 11-bit value << 3; 907d to c37d the 14-bit value + 0x6000; c57d on the
// 16-bit value after a 32-byte zero header, 256-entry tables expanded to 1024 by three interpolated entries after each input entry. The
// narrower values are rounded to nearest (DRM's drm_color_lut_extract). The last entry is repeated once. BadArgument as nv_evo_lut_shape
// or for an output view shorter than the table.
[[nodiscard]] NvEvoStatus nv_evo_lut_fill(const NvEvoChip& chip, ArrayView<const NvEvoGammaEntry> gamma, ArrayView<uint8_t> out);

// `olut` (12.2.2): the head's LUT methods. `enable` false turns the LUT off (507d to c37d), except on c57d on, where an identity table is
// always loaded, so the caller passes the identity table's surface instead (the methods are the same). `gamma_entries` is what
// nv_evo_lut_fill was given (0, 256 or 1024); `indexed` selects the 507d/827d LORES mode for 8 bpp indexed surfaces (HIRES otherwise).
struct NvEvoHeadLut {
  bool enable = false;
  uint32_t gamma_entries = 256;
  bool indexed = false;
  NvEvoSurfaceRef table;   // 256-byte aligned
};
// 507d: BASE_LUT_LO (ENABLE, MODE, ORIGIN 0) and _HI (offset >> 8); 827d adds CONTEXT_DMA_LUT; 907d/917d OUTPUT_LUT_LO (ENABLE, MODE
// INTERPOLATE_257_UNITY_RANGE or INTERPOLATE_1025_UNITY_RANGE), _HI, CONTEXT_DMA_LUT; c37d CONTROL_OUTPUT_LUT (SIZE_257 or SIZE_1025,
// RANGE UNITY, OUTPUT_MODE INTERPOLATE), OFFSET_OUTPUT_LUT, CONTEXT_DMA_OUTPUT_LUT (0 when disabled); c57d OLUT_CONTROL (INTERPOLATE,
// MODE DIRECT10, SIZE 1029), OLUT_FP_NORM_SCALE 0xffffffff, CONTEXT_DMA_OLUT, OFFSET_OLUT; ca7d the same with SURFACE_ADDRESS_HI/LO_OLUT.
// BadArgument as nv_evo_lut_shape, for an unaligned table or a disabled LUT on c57d on.
[[nodiscard]] NvEvoStatus nv_evo_head_lut(const NvEvoChip& chip, uint32_t head, const NvEvoHeadLut& lut, NvEvoMethodList& out);

// The double buffering of 9.3: two copies of a head's table, toggled on every update, so a new table is written while the old one is
// scanned out. `first` and `second` are where the two copies are (256-byte aligned, each at least the class's largest table).
class NvEvoLutBuffers {
 public:
  NvEvoLutBuffers(NvEvoSurfaceRef first, NvEvoSurfaceRef second) : copies_{first, second} {}
  // The copy to write next (not the one being scanned out).
  const NvEvoSurfaceRef& next() const { return copies_[next_]; }
  uint32_t next_index() const { return next_; }
  // After the update that made next() visible: the other copy becomes the next one.
  void flip() { next_ ^= 1u; }

 private:
  NvEvoSurfaceRef copies_[2];
  uint32_t next_ = 0;
};

// The largest table bytes of the class (for allocating NvEvoLutBuffers' copies).
uint32_t nv_evo_lut_max_bytes(const NvEvoChip& chip);

// Rounds a 16-bit value to `bits` (DRM's drm_color_lut_extract): add half a step, shift, clamp to the field.
constexpr uint32_t nv_evo_lut_extract(uint16_t value, uint32_t bits) {
  const uint32_t max = 0xffffu >> (16u - bits);
  const uint32_t rounded = bits >= 16 ? value : (value + (1u << (15u - bits))) >> (16u - bits);
  return rounded < max ? rounded : max;
}

}  // namespace hardware::nv_evo
