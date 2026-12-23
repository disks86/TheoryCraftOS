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

// The 2D commands of the Sandy Bridge blitter ring (docs/Hardware/Intel/Gen6SandyBridge.md 13.3 and the Blitter companion):
//
//  - emit_blt() encodes any of the 26 commands of the companion's section 2 from one operand structure, driven by the generated table
//    (IntelGen6BlitterTables.hpp: which BRnn each dword loads). Every field rule of section 3 is checked before a dword is written: the
//    pitch forms of 3.3 (bytes linear, dwords tiled, the 512 / 128-byte tiled multiples, the +-32 KiB and 128 KiB limits), 4 KiB
//    tiled bases, signed 16-bit coordinates with a non-empty rectangle (3.5), the 15-bit clip rectangle, the pattern alignment by colour
//    depth, the inline data sizes (whole quadwords of mono source, the 8x8 colour pattern), the mono width limit, the chroma modes, the
//    transparency combination 3.1 forbids, and that every option a command does not have is 0 (rule 3: reserved fields).
//  - The tiled bits mean X tiling unless BCS_SWCTRL selects Y (section 4): the encoder is told the register's current bits and refuses
//    an operand whose tiling does not match them.
//  - IntelGen6BltBatch writes a blit batch on top: the Y-tiling select (MI_FLUSH_DW, MI_LOAD_REGISTER_IMM 0x22200) before a command whose
//    tiling differs and its restore to 0 at the end, the setup-state tracking of 3.2 (no setup-dependent command and no clipping without
//    the state loaded in this batch, no negative pitch for the pixel and text commands), fills and copies split into chunks whose
//    coordinates fit 16 bits (bases moved by whole tiles, Mesa's 16384-pixel chunks), elements wider than 4 bytes copied as 32-bit
//    pixels, the overlap rules of section 5 (chunk order for a self-copy, the 64-byte pitch condition for linear self-copies, otherwise a
//    temporary surface), XY_SETUP_CLIP_BLT with a zero rectangle after a self-copy (rule 7), and the closing MI_FLUSH_DW with an optional
//    post-sync write (rule 8), which is also the command that follows an immediate blit (rule 4).
//
// The 29-bit address limit of the PRM's register descriptions is not enforced (the Blitter companion 3.1 and the main document's
// section 19 leave it to a hardware test); addresses must fit the commands' 32 bits.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6BlitterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen6 {

using blt::BltCommand;

enum class BltTiling : uint8_t { Linear, X, Y };
// BR13 bits 25:24.
enum class BltDepth : uint8_t { Bpp8 = 0, Rgb565 = 1, Argb1555 = 2, Bpp32 = 3 };
constexpr uint32_t blt_depth_bytes(BltDepth depth) { return depth == BltDepth::Bpp8 ? 1u : depth == BltDepth::Bpp32 ? 4u : 2u; }

namespace bltreg {
inline constexpr uint32_t kWriteAlpha = 1u << 21;
inline constexpr uint32_t kWriteRgb = 1u << 20;
inline constexpr uint32_t kSourceTiled = 1u << 15;
inline constexpr uint32_t kDestinationTiled = 1u << 11;
inline constexpr uint32_t kSolidPattern = 1u << 31;        // BR13 / BR01
inline constexpr uint32_t kClipEnable = 1u << 30;          // XY commands
inline constexpr uint32_t kRightToLeft = 1u << 30;         // SRC_COPY_BLT
inline constexpr uint32_t kMonoSourceTransparent = 1u << 29;
inline constexpr uint32_t kMonoPatternTransparent = 1u << 28;
inline constexpr uint32_t kSwctrl = 0x22200;               // BCS_SWCTRL (masked)
inline constexpr uint8_t kSwctrlSourceY = 1u << 0;
inline constexpr uint8_t kSwctrlDestinationY = 1u << 1;
inline constexpr int32_t kCoordinateMin = -32768, kCoordinateMax = 32767;
inline constexpr int32_t kClipMax = 32767;
inline constexpr int32_t kLinearPitchMax = 32767;          // bytes, signed 16 bits
inline constexpr int32_t kTiledPitchMax = 32767 * 4;       // bytes: the field holds dwords
inline constexpr uint32_t kMonoWidthMax = 32745;           // pixels (3.5)
inline constexpr uint32_t kChunk = 16384;                  // pixels per axis of one command (13.3, Mesa)
}  // namespace bltreg

struct BltSurface {
  uint64_t address = 0;             // the position of X = 0, Y = 0 (the first byte for the non-XY commands)
  int32_t pitch = 0;                // bytes, signed
  BltTiling tiling = BltTiling::Linear;
};

// Top-left inclusive, bottom-right exclusive (3.1, BR22 / BR23 / BR24 / BR25).
struct BltRect {
  int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
  int64_t width() const { return int64_t{x2} - x1; }
  int64_t height() const { return int64_t{y2} - y1; }
};

// Everything a command may load. A field the command does not have must keep its default (rule 3); emit_blt says which one is wrong.
struct BltOperands {
  BltDepth depth = BltDepth::Bpp32;       // BR13 / BR01 25:24
  uint8_t rop = 0xCC;                     // BR13 / BR01 23:16
  bool write_alpha = true;                // 32 bpp: dword 0 bit 21 (bit 20 is always set by colour-writing commands)
  bool clip = false;                      // BR13 bit 30 (XY commands)
  bool right_to_left = false;             // BR13 bit 30 (SRC_COPY_BLT only)
  bool solid_pattern = false;             // BR13 / BR01 bit 31 (mono-pattern commands)
  bool mono_source_transparent = false;   // bit 29 (mono-source and text commands)
  bool mono_pattern_transparent = false;  // bit 28 (mono-pattern commands)
  BltSurface destination;                 // BR09 and the BR13 pitch
  BltSurface source;                      // BR12 and BR11 (colour source), BR12 alone (mono source, text: linear)
  BltRect rect;                           // BR22 / BR23 (XY), also the scan line of XY_SCANLINES_BLT and the text bounds
  int32_t source_x = 0, source_y = 0;     // BR26
  uint32_t width_bytes = 0, height = 0;   // BR14 (non-XY commands)
  BltRect clip_rect;                      // BR24 / BR25 (setup commands)
  uint64_t pattern_address = 0;           // BR15 / BR07
  uint64_t mono_pattern = 0;              // BR20 (bits 31:0) and BR21 (bits 63:32): byte n = row n
  uint32_t setup_background = 0, setup_foreground = 0;     // BR05 / BR06
  uint32_t pattern_background = 0, pattern_foreground = 0; // BR16 (also the solid fill colour) / BR17
  uint32_t source_background = 0, source_foreground = 0;   // BR18 / BR19
  uint32_t chroma_low = 0, chroma_high = 0;                // BR18 / BR19 in the CHROMA commands
  uint8_t chroma_mode = 0;                // dword 0 bits 19:17 in the CHROMA commands (xx0 off)
  uint8_t mono_source_offset = 0;         // dword 0 bits 19:17: first pixel's bit in the first byte of each line
  uint8_t fixed_pattern = 0;              // dword 0 bits 18:15 (XY_MONO_PAT_FIXED_BLT)
  bool text_byte_packed = false;          // dword 0 bit 16 (text commands)
  uint8_t pattern_seed_x = 0, pattern_seed_y = 0;   // dword 0 bits 14:12 / 10:8 (pattern commands)
  uint8_t y_tiling = 0;                   // the BCS_SWCTRL bits in force (bltreg::kSwctrl*): what "tiled" means for each operand
};

// Which rule an operand breaks.
enum class BltRule : uint8_t {
  None,
  UnknownCommand,
  UnusedOption,       // rule 3: a field or option the command does not have is not 0
  Pitch,              // 3.3
  SourcePitch,        // 3.3: a linear colour source of an XY command needs a multiple of 4
  TiledAddress,       // 3.3: a tiled base must be 4 KiB aligned
  Address,            // above the commands' 32 bits
  TiledNotAllowed,    // the non-XY commands, mono sources, text and patterns are linear only
  TilingSelect,       // section 4: the tiling does not match the BCS_SWCTRL bits in force
  Coordinates,        // 3.1: outside signed 16 bits
  EmptyRectangle,     // 3.5: nothing would be drawn
  ScanLine,           // XY_SCANLINES_BLT covers exactly one line
  Clip,               // BR24 / BR25: 15-bit positive, top-left not past bottom-right
  Size,               // BR14: 13-bit height and width, not 0
  PatternAlignment,   // BR15 / BR07: 64, 128 or 256 bytes by colour depth
  Transparency,       // 3.1: mono pattern transparency with the solid pattern draws nothing
  MonoWidth,          // 3.5: at most 32,745 pixels
  Payload,            // inline data of the wrong size
  ChromaMode,         // the CHROMA transparency mode (pattern commands: destination modes only)
  FixedPattern,       // a reserved fixed pattern number
  Seed,               // a pattern seed above 7, a mono source offset above 7
  SetupMissing,       // 3.2: a setup-dependent command, or clipping, without the setup state loaded in this batch
  NegativePitch,      // 3.2: the pixel and text commands with a setup state of negative pitch
  Bounds,             // a batch helper's rectangle outside its image, or an element size the blitter cannot copy
  Overlap,            // section 5: a copy within one surface that needs a temporary surface and has none (or an unusable one)
};
const char* blt_rule_name(BltRule rule);

const blt::BltCommandInfo& blt_info(BltCommand command);
// The command's dwords with `payload` dwords of inline data.
uint32_t blt_dwords(BltCommand command, uint32_t payload);
// The inline data a variable command needs for these operands: whole quadwords of mono source (3.4: lines padded to 16 bits after the
// first pixel's bit offset), glyph bits (bit or byte packed, whole quadwords), or the 8x8 colour pattern (16, 32, 64 dwords).
uint32_t blt_payload_dwords(BltCommand command, const BltOperands& operands);
// Every rule of section 3 for this command and these operands.
BltRule blt_check(BltCommand command, const BltOperands& operands, uint32_t payload_dwords);
// One command after blt_check (BadArgument with *rule, NoSpace when the writer is full; nothing is written on failure).
[[nodiscard]] intel_mem::MemStatus emit_blt(intel_mem::IntelMemCommandWriter& w, BltCommand command, const BltOperands& operands,
                                            ArrayView<const uint32_t> payload = {}, BltRule* rule = nullptr);

// The 8 bytes of a fixed pattern as BR20 / BR21 would carry them; false for a reserved number.
[[nodiscard]] bool blt_fixed_pattern_bits(uint8_t value, uint64_t* bits);

// ---------------------------------------------------------------- batches

// A surface the batch helpers may address: its size bounds every rectangle.
struct BltImage {
  BltSurface surface;
  uint32_t width = 0, height = 0;   // in elements
  uint32_t element_bytes = 4;       // 1, 2, 4, 8 or 16 (a block of a compressed format counts as one element)
  BltDepth depth16 = BltDepth::Rgb565;   // the depth code of 2-byte elements
};

struct BltPostSync {
  uint64_t address = 0;   // GGTT, 8-byte aligned, below 4 GiB
  uint32_t value = 0;
};

class IntelGen6BltBatch {
 public:
  static constexpr uint32_t kSelectDwords = 6;   // MI_FLUSH_DW (3) and MI_LOAD_REGISTER_IMM (3)
  static constexpr uint32_t kFlushDwords = 3;

  explicit IntelGen6BltBatch(intel_mem::IntelMemCommandWriter& w) : w_(w) {}
  IntelGen6BltBatch(const IntelGen6BltBatch&) = delete;
  IntelGen6BltBatch& operator=(const IntelGen6BltBatch&) = delete;

  // Any command: the Y-tiling select first when the operands' tiling differs from BCS_SWCTRL (operands.y_tiling is set by the
  // batch), then the 3.2 checks, then emit_blt. A self-copy (XY_SRC_COPY_BLT family with equal bases) is followed by the zero clip.
  [[nodiscard]] intel_mem::MemStatus command(BltCommand command, const BltOperands& operands, ArrayView<const uint32_t> payload = {},
                                             BltRule* rule = nullptr);
  // A solid fill with XY_COLOR_BLT (ROP 0xF0). Elements wider than 4 bytes are filled with `colour` in every dword.
  [[nodiscard]] intel_mem::MemStatus fill(const BltImage& destination, const BltRect& rect, uint32_t colour, BltRule* rule = nullptr);
  // A copy with XY_SRC_COPY_BLT (ROP 0xCC) of `rect` of `destination` from (source_x, source_y) of `source`. A copy within one surface
  // that the rules of section 5 do not allow directly goes through `temporary` (BadArgument without one).
  [[nodiscard]] intel_mem::MemStatus copy(const BltImage& source, int32_t source_x, int32_t source_y, const BltImage& destination,
                                          const BltRect& rect, const BltImage* temporary = nullptr, BltRule* rule = nullptr);
  // MI_FLUSH_DW alone: what a later blit of this batch that reads a result needs between them.
  [[nodiscard]] intel_mem::MemStatus flush();
  // The end of the blit sequence: BCS_SWCTRL back to X tiling when it was changed, then MI_FLUSH_DW with the post-sync write when given.
  [[nodiscard]] intel_mem::MemStatus finish(const BltPostSync* post_sync = nullptr);

  uint8_t y_tiling() const { return swctrl_; }
  bool setup_loaded() const { return setup_; }
  bool clip_loaded() const { return clip_; }
  // An immediate blit is the last command: something must follow it before the ring runs empty (rule 4).
  bool needs_following_command() const { return immediate_last_; }
  uint32_t commands() const { return commands_; }

 private:
  [[nodiscard]] intel_mem::MemStatus select(uint8_t bits);
  [[nodiscard]] intel_mem::MemStatus emit_flush_dw(const BltPostSync* post_sync);
  [[nodiscard]] intel_mem::MemStatus copy_direct(const BltImage& source, int32_t source_x, int32_t source_y, const BltImage& destination,
                                                 const BltRect& rect, bool common_base, BltRule* rule);
  [[nodiscard]] intel_mem::MemStatus zero_clip();

  intel_mem::IntelMemCommandWriter& w_;
  uint8_t swctrl_ = 0;
  bool setup_ = false, clip_ = false, setup_negative_pitch_ = false;
  BltTiling setup_tiling_ = BltTiling::Linear;
  bool immediate_last_ = false, zero_clip_last_ = false;
  uint32_t commands_ = 0;
};

}  // namespace hardware::intel_gen6
