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

// Sprite planes (docs/Hardware/Intel/DisplayLegacy.md section 5.3, alignment of section 9, colour of section 5.6):
//   G4x               one video sprite per pipe, the DVS block with the G4x six-point gamma (DVSGAMC_G4X)
//   Ironlake, SNB     one sprite per pipe, the DVS block with the 16-point gamma (DVSGAMC_ILK, DVSGAMCMAX_ILK); Sandy Bridge has more formats
//   IVB, HSW, BDW     one sprite per pipe, the SPR block (SPRGAMC: only the fp16 amplitude fix on Ivy Bridge and Haswell)
//   VLV, CHV          two sprites per pipe, the SP block (index 2 * pipe + sprite); Cherryview pipe B sprites add the YCbCr CSC and mirror
//
// As for the primary plane, a pure part (check_sprite, compute_sprite) gives the register values or why the hardware cannot show the
// state, and write_sprite() writes them in the order of section 5.3: stride, position, size, offsets, scale, colour key, control, then
// the surface address, which arms the update. The single-buffered colour registers (sprite gamma, Valleyview/Cherryview SPCLRC) follow
// the arming write; the Cherryview pipe B CSC precedes the control write. The caller runs write_sprite() inside the scan-line evasion
// of IntelDisplayLegacyPlane.hpp when it must land in one frame with other plane updates.
//
// Facts the document leaves open (format codes and byte orders, the stride and scaling limits, the sprite gamma ramps, which parts set
// the trickle-feed bit) were settled from the reference driver; the status file lists them.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyColor.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"

namespace hardware::intel_display_legacy {

// The register block a platform's sprites use.
enum class SpriteFamily : uint8_t {
  None,      // Gen2 to i965GM: no sprite (the video overlay instead)
  G4x,       // DVS, G4x gamma
  Ironlake,  // DVS, Ironlake gamma (Ironlake and Sandy Bridge)
  IvyBridge, // SPR (Ivy Bridge, Haswell, Broadwell)
  Valleyview // SP (Valleyview, Cherryview)
};
[[nodiscard]] SpriteFamily sprite_family(Platform platform);

// Sprite pixel formats, named by their DRM fourcc (memory order: x8r8g8b8 is B, G, R, X; YUYV is Y0, U, Y1, V).
enum class SpriteFormat : uint8_t {
  Xrgb8888,
  Xbgr8888,
  Argb8888,
  Abgr8888,
  Xrgb2101010,
  Xbgr2101010,
  Argb2101010,
  Abgr2101010,
  Xrgb16161616F,
  Xbgr16161616F,
  Rgb565,
  C8,
  Yuyv,
  Yvyu,
  Uyvy,
  Vyuy,
};
[[nodiscard]] uint8_t sprite_bytes_per_pixel(SpriteFormat format);
[[nodiscard]] bool sprite_format_is_yuv(SpriteFormat format);
// Whether the sprites of `pipe` on `platform` can show the format (G4x and Ironlake: x8r8g8b8 and packed YUV; Sandy Bridge to Broadwell:
// plus x8b8g8r8, the 10-bit and the fp16 RGB formats; Valleyview/Cherryview: C8, RGB565, the 8-bit RGB with and without alpha, x2b10g10r10
// and a2b10g10r10, packed YUV; Cherryview pipe B adds x2r10g10b10 and a2r10g10b10).
[[nodiscard]] bool sprite_format_supported(Platform platform, uint8_t pipe, SpriteFormat format);
// The largest stride in bytes (G4x to Ivy Bridge: X-tiled min(4096 * cpp, 16 KiB), linear 16 KiB; Haswell/Broadwell min(8192 * cpp,
// 16 KiB); Valleyview/Cherryview: X-tiled min(4096 * cpp, 16 KiB), linear 32 KiB). 0 on platforms without sprites.
[[nodiscard]] uint32_t max_sprite_stride(Platform platform, SpriteFormat format, Tiling tiling);
// Section 9: 4 KiB, 128 KiB when an IOMMU translates display accesses (Sandy Bridge to Broadwell).
[[nodiscard]] uint32_t sprite_surface_alignment(Platform platform, bool vtd);

enum class SpriteKeyMode : uint8_t {
  None,
  Source,       // pixels of the sprite between key_min and key_max (under key_mask) are transparent
  Destination,  // the sprite shows only where the planes below match the key (not on Valleyview/Cherryview)
};

enum class YuvRange : uint8_t { Limited, Full };

struct Sprite {
  uint8_t pipe = 0;
  uint8_t sprite = 0;               // 0, or 1 on Valleyview/Cherryview
  SpriteFormat format = SpriteFormat::Xrgb8888;
  Tiling tiling = Tiling::Linear;
  uint32_t surface = 0;             // GGTT address of the buffer's first byte
  uint32_t stride = 0;              // bytes
  uint16_t src_x = 0, src_y = 0;    // first pixel read, inside the buffer
  uint16_t src_w = 0, src_h = 0;    // source rectangle in pixels
  int32_t dst_x = 0, dst_y = 0;     // destination rectangle on the pipe; must lie inside the pipe (the caller clips)
  uint16_t dst_w = 0, dst_h = 0;
  uint16_t pipe_w = 0, pipe_h = 0;  // the pipe source size (PIPESRC) the destination is checked against
  bool interlaced = false;          // the pipe runs an interlaced mode (scaling needs an even source height of at least 6)
  bool rotate_180 = false;
  bool reflect_x = false;           // Cherryview pipe B only, and not together with rotate_180
  YuvMatrix matrix = YuvMatrix::Bt601;
  YuvRange range = YuvRange::Limited;
  SpriteKeyMode key = SpriteKeyMode::None;
  uint32_t key_min = 0, key_mask = 0, key_max = 0;
  bool gamma = true;                // through the pipe gamma
  bool csc = false;                 // through the pipe CSC (Ironlake and later, not Valleyview/Cherryview)
  bool vtd = false;
};

enum class SpriteCheck : uint8_t {
  Ok,
  NoSprites,          // the platform has no sprite planes
  NoSuchSprite,       // pipe or sprite index the platform does not have
  FormatUnsupported,
  EmptySprite,        // a source or destination size of 0
  OutsidePipe,        // the destination rectangle leaves the pipe
  StrideTooLarge,
  StrideMisaligned,   // not a multiple of 64 bytes (X-tiled: 512)
  StrideTooSmall,     // a line of the source does not fit in the stride
  SurfaceMisaligned,
  OffsetTooLarge,     // the source offset does not fit the offset registers or the address space
  OddYuvPosition,     // packed YUV with an odd source x or width (4:2:2 shares chroma between pixel pairs)
  ScalingUnsupported, // a scaled sprite on a platform or format that cannot scale
  ScaleOutOfRange,    // downscaling beyond the platform's factor
  ScaledSourceSize,   // a scaled source outside 3 x 3 (6 lines interlaced, even) to 2048 x 2048
  ScaledFetchTooWide, // a scaled sprite fetching more than 4096 bytes per line, or a stride above 4096
  RotationUnsupported,
  KeyUnsupported,     // destination key on Valleyview/Cherryview
  CscUnsupported,
};
[[nodiscard]] const char* sprite_check_name(SpriteCheck check);

// Which gamma ramp the update loads into the sprite's own gamma registers (single-buffered).
enum class SpriteGammaLoad : uint8_t {
  None,
  G4xLinear,      // DVSGAMC_G4X: six points of an identity ramp, packed YUV sources only
  IronlakeLinear, // DVSGAMC_ILK 16 points and DVSGAMCMAX_ILK: identity ramp, packed YUV sources only
  IvbFp16Boost,   // SPRGAMC, SPRGAMC16/17: the fp16 ramp times four (Ivy Bridge, Haswell: fp16 sprites read at a quarter amplitude)
  VlvLinear,      // SPGAMC: as G4xLinear
};

struct SpriteRegisters {
  SpriteFamily family = SpriteFamily::None;
  uint8_t index = 0;            // the register instance: pipe (DVS, SPR) or 2 * pipe + sprite (SP)
  uint8_t pipe = 0;
  uint32_t control = 0;
  uint32_t stride = 0;
  uint32_t position = 0;
  uint32_t size = 0;
  bool hsw_offset = false;      // Haswell/Broadwell: SPROFFSET instead of SPRLINOFF and SPRTILEOFF
  uint32_t linoff = 0;
  uint32_t tileoff = 0;         // SPRTILEOFF/DVSTILEOFF/SPTILEOFF, or SPROFFSET
  bool has_scaler = false;      // DVSSCALE (G4x, Ironlake, Sandy Bridge) or SPRSCALE (Ivy Bridge only)
  uint32_t scale = 0;
  bool key = false;
  uint32_t key_min = 0, key_mask = 0, key_max = 0;
  bool const_alpha = false;     // Valleyview/Cherryview: SPCONSTALPHA written 0
  uint32_t surface = 0;
  SpriteGammaLoad gamma = SpriteGammaLoad::None;
  bool chv_csc = false;         // Cherryview pipe B with a YUV source: the sprite CSC is loaded
  YuvMatrix matrix = YuvMatrix::Bt601;
  bool color_control = false;   // Valleyview/Cherryview: SPCLRC0/1
  SpriteColorControl clrc;
};

[[nodiscard]] SpriteCheck check_sprite(const Chip& chip, const Sprite& sprite);
[[nodiscard]] Optional<SpriteRegisters> compute_sprite(const Chip& chip, const Sprite& sprite, SpriteCheck* why = nullptr);
void write_sprite(const DisplayIo& io, const SpriteRegisters& registers);
// Checks, computes and writes. InvalidArgument when the check fails (nothing is written); WrongPlatform without sprites.
[[nodiscard]] DisplayStatus program_sprite(const DisplayIo& io, const Sprite& sprite, SpriteCheck* why = nullptr);
// Off: the control register 0, the scaler 0 where it exists, then the surface register 0 to arm. InvalidArgument for a sprite the
// platform does not have, WrongPlatform without sprites.
[[nodiscard]] DisplayStatus disable_sprite(const DisplayIo& io, uint8_t pipe, uint8_t sprite = 0);

// The gamma values of a ramp (for tests and for readback): G4x/VLV points 1 to 6 of the uneven 8-point ramp (inputs 0, 1, 2, 4, 8, 16, 24,
// 32 of 32, outputs (in << 8) / 32) as `v << 16 | v << 8 | v`; Ironlake points 0 to 15 of the 17-point ramp ((i << 10) / 16) and the
// maximum 1024; Ivy Bridge fp16 points min(4 * i * 1024 / 16, 1023), then 1024 and 3 << 10.
struct SpriteGammaRamp {
  uint8_t count = 0;            // entries of `entries` used (6 or 16)
  uint32_t entries[16] = {};
  uint32_t max_16 = 0;          // DVSGAMCMAX_ILK, or SPRGAMC16 (each of the three colours)
  uint32_t max_17 = 0;          // SPRGAMC17 (Ivy Bridge/Haswell only)
};
[[nodiscard]] SpriteGammaRamp sprite_gamma_ramp(SpriteGammaLoad load);

}  // namespace hardware::intel_display_legacy
