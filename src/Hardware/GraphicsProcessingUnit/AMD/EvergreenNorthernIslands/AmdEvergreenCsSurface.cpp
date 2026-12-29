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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCsSurface.hpp"

namespace hardware::amd_evergreen {
namespace {

// The data formats by code. Bytes per block follow the bit widths in the code names (R600R700.md 11.14); the formats whose size the
// name does not settle (24- and 48-bit codes, which occupy 4 and 8 bytes, the 1-bit code, which counts as one byte per pixel) are
// listed in the status file's open gaps.
struct FormatTable {
  CsFormat entries[64] = {};
};
constexpr FormatTable build_formats() {
  FormatTable t;
  auto set = [&t](uint32_t code, uint8_t bw, uint8_t bh, uint8_t bytes, bool colour, bool evergreen_only = false) {
    t.entries[code] = CsFormat{bw, bh, bytes, colour, evergreen_only};
  };
  // 8 bits
  set(0x01, 1, 1, 1, true);    // 8
  set(0x02, 1, 1, 1, true);    // 4_4
  set(0x03, 1, 1, 1, true);    // 3_3_2
  set(0x25, 1, 1, 1, false);   // 1
  // 16 bits
  set(0x05, 1, 1, 2, true);    // 16
  set(0x06, 1, 1, 2, true);    // 16_FLOAT
  set(0x07, 1, 1, 2, true);    // 8_8
  set(0x08, 1, 1, 2, true);    // 5_6_5
  set(0x09, 1, 1, 2, true);    // 6_5_5
  set(0x0A, 1, 1, 2, true);    // 1_5_5_5
  set(0x0B, 1, 1, 2, true);    // 4_4_4_4
  set(0x0C, 1, 1, 2, true);    // 5_5_5_1
  // 24 bits, stored in 4 bytes
  set(0x2C, 1, 1, 4, false);   // 8_8_8
  // 32 bits
  set(0x0D, 1, 1, 4, true);    // 32
  set(0x0E, 1, 1, 4, true);    // 32_FLOAT
  set(0x0F, 1, 1, 4, true);    // 16_16
  set(0x10, 1, 1, 4, true);    // 16_16_FLOAT
  set(0x11, 1, 1, 4, true);    // 8_24
  set(0x12, 1, 1, 4, true);    // 8_24_FLOAT
  set(0x13, 1, 1, 4, true);    // 24_8
  set(0x14, 1, 1, 4, true);    // 24_8_FLOAT
  set(0x15, 1, 1, 4, true);    // 10_11_11
  set(0x16, 1, 1, 4, true);    // 10_11_11_FLOAT
  set(0x17, 1, 1, 4, true);    // 11_11_10
  set(0x18, 1, 1, 4, true);    // 11_11_10_FLOAT
  set(0x19, 1, 1, 4, true);    // 2_10_10_10
  set(0x1A, 1, 1, 4, true);    // 8_8_8_8
  set(0x1B, 1, 1, 4, true);    // 10_10_10_2
  set(0x2B, 1, 1, 4, false);   // 5_9_9_9_SHAREDEXP
  set(0x29, 1, 1, 4, false);   // 32_AS_8
  set(0x2A, 1, 1, 4, false);   // 32_AS_8_8
  set(0x38, 1, 1, 4, false, true);   // 32_AS_32_32_32_32
  // 48 bits, stored in 8 bytes
  set(0x2D, 1, 1, 8, false);   // 16_16_16
  set(0x2E, 1, 1, 8, false);   // 16_16_16_FLOAT
  // 64 bits
  set(0x1C, 1, 1, 8, true);    // X24_8_32_FLOAT
  set(0x1D, 1, 1, 8, true);    // 32_32
  set(0x1E, 1, 1, 8, true);    // 32_32_FLOAT
  set(0x1F, 1, 1, 8, true);    // 16_16_16_16
  set(0x20, 1, 1, 8, true);    // 16_16_16_16_FLOAT
  // 96 bits
  set(0x2F, 1, 1, 12, false);  // 32_32_32
  set(0x30, 1, 1, 12, false);  // 32_32_32_FLOAT
  // 128 bits
  set(0x22, 1, 1, 16, true);   // 32_32_32_32
  set(0x23, 1, 1, 16, true);   // 32_32_32_32_FLOAT
  // 4:2:2 subsampled: one block is two pixels in four bytes
  set(0x27, 2, 1, 4, false);   // GB_GR
  set(0x28, 2, 1, 4, false);   // BG_RG
  // block compressed: 4x4 pixels
  set(0x31, 4, 4, 8, false);   // BC1
  set(0x32, 4, 4, 16, false);  // BC2
  set(0x33, 4, 4, 16, false);  // BC3
  set(0x34, 4, 4, 8, false);   // BC4
  set(0x35, 4, 4, 16, false);  // BC5
  set(0x36, 4, 4, 16, false, true);  // BC6
  set(0x37, 4, 4, 16, false, true);  // BC7
  return t;
}
constexpr FormatTable kFormats = build_formats();

// Codes 0..3 -> 1, 2, 4, 8; tile split 0..6 -> 64 .. 4096.
constexpr uint32_t pow2_code(uint32_t code) { return 1u << code; }

uint32_t round_up_pow2(uint32_t value) {
  if (value <= 1) return 1;
  if (value > 0x80000000u) [[unlikely]] return 0x80000000u;
  return 1u << (32 - __builtin_clz(value - 1));
}

}  // namespace

bool cs_geometry_from_tile_config(uint32_t tile_config, CsGeometry* out) {
  const uint32_t pipes = tile_config & 0xF, banks = (tile_config >> 4) & 0xF, group = (tile_config >> 8) & 0xF,
                 row = (tile_config >> 12) & 0xF;
  if (pipes > 3 || banks > 2 || group > 1 || row > 2) [[unlikely]] return false;
  out->pipes = 1u << pipes;
  out->banks = 4u << banks;
  out->group_bytes = 256u << group;
  out->row_bytes = 1024u << row;
  return true;
}

uint32_t cs_bank_count_code(uint32_t banks) {
  switch (banks) {
    case 2: return 0;
    case 4: return 1;
    case 8: return 2;
    case 16: return 3;
    default: return 0;
  }
}

const CsFormat* cs_format(uint32_t code) {
  if (code >= 64) [[unlikely]] return nullptr;
  const CsFormat& f = kFormats.entries[code];
  return f.bytes != 0 ? &f : nullptr;
}

const char* cs_surface_error_name(CsSurfaceError error) {
  switch (error) {
    case CsSurfaceError::None: return "none";
    case CsSurfaceError::Format: return "unknown format";
    case CsSurfaceError::ArrayMode: return "unknown array mode";
    case CsSurfaceError::Banks: return "bad bank count code";
    case CsSurfaceError::BankWidth: return "bad bank width code";
    case CsSurfaceError::BankHeight: return "bad bank height code";
    case CsSurfaceError::MacroAspect: return "bad macro-tile aspect code";
    case CsSurfaceError::TileSplit: return "bad tile split code";
    case CsSurfaceError::Samples: return "no samples";
    case CsSurfaceError::Pitch: return "pitch not aligned";
    case CsSurfaceError::Height: return "height not aligned";
  }
  return "unknown";
}

CsSurfaceError cs_surface_decode(CsSurface& s) {
  const CsFormat* format = cs_format(s.format);
  if (!format) [[unlikely]] return CsSurfaceError::Format;
  s.bpe = format->bytes;
  if (s.nsamples == 0) [[unlikely]] return CsSurfaceError::Samples;
  switch (s.mode) {
    case kCsLinearGeneral:
    case kCsLinearAligned:
    case kCs1dTiled: return CsSurfaceError::None;
    case kCs2dTiled: break;
    default: return CsSurfaceError::ArrayMode;
  }
  if (s.bank_code > 3) [[unlikely]] return CsSurfaceError::Banks;
  if (s.bank_width_code > 3) [[unlikely]] return CsSurfaceError::BankWidth;
  if (s.bank_height_code > 3) [[unlikely]] return CsSurfaceError::BankHeight;
  if (s.macro_aspect_code > 3) [[unlikely]] return CsSurfaceError::MacroAspect;
  if (s.tile_split_code > 6) [[unlikely]] return CsSurfaceError::TileSplit;
  s.banks = 2u << s.bank_code;
  s.bank_width = pow2_code(s.bank_width_code);
  s.bank_height = pow2_code(s.bank_height_code);
  s.macro_aspect = pow2_code(s.macro_aspect_code);
  s.tile_split = 64u << s.tile_split_code;
  return CsSurfaceError::None;
}

CsSurfaceError cs_surface_layout(const CsGeometry& g, CsSurface& s, bool check) {
  if (s.bpe == 0 || s.nsamples == 0) [[unlikely]] return CsSurfaceError::Format;
  const uint64_t nbx = s.nbx, nby = s.nby, bpe = s.bpe, samples = s.nsamples;
  switch (s.mode) {
    case kCsLinearGeneral:
      s.pitch_align = 1;
      s.height_align = 1;
      s.base_align = bpe;
      s.layer_bytes = nbx * nby * bpe * samples;
      return CsSurfaceError::None;
    case kCsLinearAligned: {
      const uint32_t by_group = g.group_bytes / s.bpe;
      s.pitch_align = by_group > 64 ? by_group : 64;
      s.height_align = 1;
      s.base_align = g.group_bytes;
      s.layer_bytes = nbx * nby * bpe * samples;
      // Old user space: a 32-block row is accepted where the alignment is 64.
      if (check && (s.nbx % s.pitch_align) != 0 && !(s.pitch_align == 64 && s.nbx == 32)) [[unlikely]] return CsSurfaceError::Pitch;
      return CsSurfaceError::None;
    }
    case kCs1dTiled: {
      const uint64_t divisor = 8 * bpe * samples;
      const uint64_t by_group = g.group_bytes / divisor;
      s.pitch_align = by_group > 8 ? static_cast<uint32_t>(by_group) : 8;
      s.height_align = 8;
      s.base_align = g.group_bytes;
      s.layer_bytes = nbx * nby * bpe;
      if (check && (s.nbx % s.pitch_align) != 0) [[unlikely]] return CsSurfaceError::Pitch;
      if (check && (s.nby % 8) != 0) [[unlikely]] return CsSurfaceError::Height;
      return CsSurfaceError::None;
    }
    case kCs2dTiled: {
      if (s.banks == 0 || s.bank_width == 0 || s.bank_height == 0 || s.macro_aspect == 0 || s.tile_split == 0) [[unlikely]] {
        return CsSurfaceError::Banks;   // cs_surface_decode was not run
      }
      const uint64_t tile_bytes = 64 * bpe * samples;
      const uint64_t split_slices = tile_bytes > s.tile_split ? tile_bytes / s.tile_split : 1;
      const uint64_t piece = tile_bytes < s.tile_split ? tile_bytes : s.tile_split;
      const uint64_t palign = uint64_t{8} * s.bank_width * g.pipes * s.macro_aspect;
      const uint64_t halign = uint64_t{8} * s.bank_height * s.banks / s.macro_aspect;
      const uint64_t macro_bytes = (palign / 8) * (halign / 8) * piece;
      s.pitch_align = static_cast<uint32_t>(palign);
      s.height_align = static_cast<uint32_t>(halign);
      s.base_align = macro_bytes;
      s.layer_bytes = (nbx / palign) * (nby / halign) * macro_bytes * split_slices;
      if (check && (nbx % palign) != 0) [[unlikely]] return CsSurfaceError::Pitch;
      if (check && (nby % halign) != 0) [[unlikely]] return CsSurfaceError::Height;
      return CsSurfaceError::None;
    }
    default: return CsSurfaceError::ArrayMode;
  }
}

CsSurfaceError cs_surface_check(const CsGeometry& geometry, CsSurface& surface) {
  const CsSurfaceError error = cs_surface_decode(surface);
  if (error != CsSurfaceError::None) [[unlikely]] return error;
  return cs_surface_layout(geometry, surface, true);
}

bool cs_fits(uint64_t offset, uint64_t layer_bytes, uint64_t layers, uint64_t size) {
  uint64_t total = 0;
  if (__builtin_mul_overflow(layer_bytes, layers, &total)) [[unlikely]] return false;
  return offset <= size && total <= size - offset;
}

uint32_t cs_blocks_x(uint32_t format, uint32_t pixels) {
  const CsFormat* f = cs_format(format);
  if (!f) [[unlikely]] return 0;
  return static_cast<uint32_t>((uint64_t{pixels} + f->block_width - 1) / f->block_width);
}

uint32_t cs_blocks_y(uint32_t format, uint32_t pixels) {
  const CsFormat* f = cs_format(format);
  if (!f) [[unlikely]] return 0;
  return static_cast<uint32_t>((uint64_t{pixels} + f->block_height - 1) / f->block_height);
}

uint32_t cs_mip_size(uint32_t size, uint32_t level) {
  const uint32_t shifted = level >= 32 ? 0 : size >> level;
  return round_up_pow2(shifted > 1 ? shifted : 1);
}

}  // namespace hardware::amd_evergreen
