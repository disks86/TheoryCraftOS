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

// GFX9 surface metadata (docs/Hardware/AMD/Vega.md 11.7, Vega.SwizzleEquations.md section 4): the metadata equations of every
// graphics configuration (DCC for 2D and thick surfaces, HTILE, CMASK; generated into AmdGfx9MetaEquations.hpp), the size of a
// metadata surface and the byte address of a key, the metadata pipe bits, the scan-out DCC rules of the APUs, the CMASK slice
// grouping, and the AMD format modifiers of GFX9 (field layout of Navi1x.md 11.12, values of Vega.md 11.7). The kernel uses it to
// check that a framebuffer's metadata fits the buffer the modifier describes, and to read keys from the CPU.
//
// Pure functions: no state, no allocation.
//
// Decisions (status file D18-D20): a mipmapped surface's metadata is addressed in mip-chain coordinates, the mip's position of 11.5
// step 9 times the block size plus the element's coordinate inside the mip; a mip inside the mip tail has no such position in the
// document and is refused (gap G-METAMIP). The equations are those of the GB_ADDR_CONFIG values of the companion: a board whose
// register reports other SE or RB fields (a harvested Vega 20 or Renoir) has no equations (gap G-METAHARVEST). The modifier's RB
// field is log2 of all render backends (SEs x RBs per SE) and its PIPE field log2 pipes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9MetaEquations.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Swizzle.hpp"

namespace hardware::amd_gfx9 {

// The equation set of a chip with its GB_ADDR_CONFIG value (5.3). Empty for Arcturus and Aldebaran (no graphics pipe) and for a value
// the companion has no equations for.
Optional<MetaConfig> meta_config(Chip chip, uint32_t gb_addr_config);

// 11.7: the pipes the metadata addressing uses: min(log2 pipes + log2 SEs, 5) when pipe aligned, capped at block bits - 8 for XOR
// modes; 0 when not aligned.
uint32_t metadata_pipe_bits(const AddrConfig& config, SwizzleMode mode, bool pipe_aligned);

// The equation for a data surface, or null: DCC 2D for a 2D surface in 64KB_S_X / 64KB_D_X / 64KB_R_X; DCC 3D for a thick surface in
// 64KB_S_X or 64KB_Z_X (single sample); HTILE for a 2D 64KB_Z_X depth surface of 2- or 4-byte elements; CMASK for a 2D surface in
// any 64 KiB _X mode (of a multisampled surface's FMASK). `aligned` is pipe and RB aligned (both or neither).
const MetaEquation* find_meta_equation(MetaConfig config, MetaKind kind, const SurfaceLayout& data, bool aligned);

// The nibble address an equation gives for a pixel (x, y, z, sample) inside metadata block `block_index`.
uint64_t meta_nibble_address(const MetaEquation& equation, uint32_t x, uint32_t y, uint32_t z, uint32_t sample, uint64_t block_index);

enum class MetaStatus : uint8_t {
  kOk,
  kNoEquation,     // the kind does not apply to the surface (mode, element size, samples, thick) or the chip has no equations
  kBadArgument,    // a coordinate outside the surface
  kUnsupported,    // a mip inside the mip tail (gap G-METAMIP)
};

struct MetaSurface {
  const MetaEquation* equation = nullptr;
  uint32_t blocks_per_row = 0, blocks_per_column = 0, layers = 0;   // metadata blocks over the data surface's mip chain
  uint64_t blocks = 0;
  uint32_t rest_shift = 0;       // K of the final term m<K>
  uint32_t rest_position = 0;    // the nibble-address bit it is placed at
  uint64_t size_bytes = 0;
  uint32_t pipe_bits = 0;        // P
  uint32_t z_extent = 0;         // slices (2D) or the chain depth (thick) the metadata covers
  uint32_t x_extent = 0, y_extent = 0;
};
[[nodiscard]] MetaStatus compute_meta_surface(MetaConfig config, MetaKind kind, const SurfaceLayout& data, bool aligned,
                                              MetaSurface* out);

struct MetaAddress {
  uint64_t byte;       // from the metadata base
  bool high_nibble;    // the key's nibble inside the byte (CMASK; DCC and HTILE keys start on a byte)
};
// The key of an element of the data surface: (nibble address >> 1) XOR ((pipe_bank_xor & (2^P - 1)) << 8) (11.7).
[[nodiscard]] MetaStatus meta_address(const MetaSurface& meta, const SurfaceLayout& data, const ElementCoord& coord,
                                      uint32_t pipe_bank_xor, MetaAddress* out);

// 11.7, scan-out DCC on the APUs (DCN 1.0 / 2.1): kDirect renders the unaligned layout the display reads (one RB), kRetile renders
// aligned DCC and keeps a displayable copy made by a compute pass (more than 4 CUs), kNone has no displayable DCC (discrete chips,
// elements other than 4 bytes, an APU with 4 CUs or fewer and more than one RB).
enum class DisplayDcc : uint8_t { kNone, kDirect, kRetile };
DisplayDcc display_dcc(Chip chip, uint32_t render_backends, uint32_t compute_units, uint32_t log2_bpe);
// The displayable DCC parameters: neither RB- nor pipe-aligned, independent 64-byte blocks, 64-byte maximum compressed block.
inline constexpr uint32_t kDisplayDccMaxCompressedBlock = 64;
// 11.7: constant-encode DCC (Raven2, Renoir, Green Sardine: an APU newer than Raven, or a Raven-family part with external revision
// 0x81 or later).
bool dcc_constant_encode(Chip chip, uint8_t rev_id);

// 11.7: how many consecutive slices share CMASK (1 = contiguous slices). Vega 10 / Vega 20 with 8 samples: 8 / gcd(c, 8), c =
// ceil(w / 1024) x ceil(h / 1024); Vega 12: c = ceil(w / 1024) x ceil(h / 512), 4 / gcd(c, 4) with 8 samples, else 2 / gcd(c, 2).
uint32_t cmask_slice_group(Chip chip, uint32_t width, uint32_t height, uint32_t log2_samples);

// DRM format modifiers (vendor AMD = 0x02 in bits 63:56).
inline constexpr uint64_t kModifierVendorAmd = 0x02;
inline constexpr uint8_t kTileVersionGfx9 = 1;
struct AmdModifier {
  uint8_t tile_version = 0;
  uint8_t tile = 0;                   // swizzle mode
  bool dcc = false, dcc_retile = false, dcc_pipe_align = false, dcc_independent_64b = false, dcc_independent_128b = false;
  uint8_t dcc_max_compressed_block = 0;   // 0 64 B, 1 128 B, 2 256 B
  bool dcc_constant_encode = false;
  uint8_t pipe_xor_bits = 0, bank_xor_bits = 0, packers = 0, rb = 0, pipe = 0;
};
uint64_t encode_modifier(const AmdModifier& modifier);
// Empty for another vendor, a value with bits set outside the fields, or a field value out of range.
Optional<AmdModifier> decode_modifier(uint64_t value);
// The GFX9 modifier of a swizzle mode: version 1, PIPE_XOR_BITS and BANK_XOR_BITS of the mode's block (11.6), PIPE and RB. With
// `dcc.enabled` it carries the displayable DCC parameters of 11.7 (independent 64-byte blocks, 64-byte maximum compressed block), the
// pipe alignment chosen, DCC_RETILE and constant encode as asked.
struct DccChoice {
  bool enabled = false;
  bool pipe_aligned = false;
  bool retile = false;
  bool constant_encode = false;
};
AmdModifier gfx9_modifier(const AddrConfig& config, SwizzleMode mode, const DccChoice& dcc);

}  // namespace hardware::amd_gfx9
