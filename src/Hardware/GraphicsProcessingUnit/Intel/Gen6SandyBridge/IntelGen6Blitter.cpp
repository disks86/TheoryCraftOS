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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Blitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"

namespace hardware::intel_gen6 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t k4G = uint64_t{1} << 32;
constexpr uint64_t kTileBytes = 4096;

// Opcodes the rules single out.
constexpr uint8_t kOpSrcCopy = 0x43, kOpSetup = 0x01, kOpSetupClip = 0x03, kOpSetupMonoPattern = 0x11, kOpPixel = 0x24,
                  kOpText = 0x26, kOpTextImmediate = 0x31, kOpScanlines = 0x25, kOpMonoPatFixed = 0x59, kOpSrcCopyChroma = 0x73,
                  kOpPatChroma = 0x76, kOpPatChromaImmediate = 0x77, kOpXySrcCopy = 0x53;

// What one command uses, derived from the generated field list.
struct Uses {
  uint32_t fields = 0;   // bit n: BRnn present
  bool br(uint32_t n) const { return (fields >> n) & 1u; }
  bool xy = false, chroma = false, pattern_chroma = false, text = false, mono_source = false, colour_source = false,
       mono_pattern = false, colour_pattern = false, fixed = false, writes_colour = false, control = false, setup = false;
  bool pattern() const { return mono_pattern || colour_pattern || fixed; }
};

Uses uses_of(const blt::BltCommandInfo& info) {
  Uses u;
  for (uint32_t i = 0; i < info.field_count; ++i) u.fields |= 1u << info.fields[i];
  u.xy = info.xy;
  u.chroma = info.opcode == kOpSrcCopyChroma || info.opcode == kOpPatChroma || info.opcode == kOpPatChromaImmediate;
  u.pattern_chroma = info.opcode == kOpPatChroma || info.opcode == kOpPatChromaImmediate;
  u.text = info.opcode == kOpText || info.opcode == kOpTextImmediate;
  u.colour_source = u.br(11);
  u.mono_source = !u.chroma && u.br(18) && (u.br(12) || info.payload == blt::BltPayload::MonoSource);
  u.mono_pattern = u.br(20);
  u.fixed = info.opcode == kOpMonoPatFixed;
  u.colour_pattern = u.br(15) || u.br(7) || info.payload == blt::BltPayload::ColourPattern;
  u.writes_colour = info.opcode != kOpSetupClip;
  u.control = u.br(13) || u.br(1);
  u.setup = info.uses_setup;
  return u;
}

bool fits16(int64_t v) { return v >= bltreg::kCoordinateMin && v <= bltreg::kCoordinateMax; }
uint32_t pack(int32_t y, int32_t x) { return (static_cast<uint32_t>(y) << 16) | (static_cast<uint32_t>(x) & 0xFFFFu); }
uint32_t round_up(uint64_t v, uint64_t a) { return static_cast<uint32_t>((v + a - 1) / a * a); }

BltRule check_pitch(const BltSurface& s, bool linear_multiple_of_4) {
  if (s.tiling == BltTiling::Linear) {
    if (!fits16(s.pitch)) [[unlikely]] return BltRule::Pitch;
    if (linear_multiple_of_4 && (s.pitch & 3) != 0) [[unlikely]] return BltRule::SourcePitch;
    return BltRule::None;
  }
  // Tiled: a positive byte pitch, a multiple of the tile width, at most 32767 dwords. The companion gives no negative tiled pitch.
  const int32_t multiple = s.tiling == BltTiling::X ? 512 : 128;
  if (s.pitch <= 0 || s.pitch % multiple != 0 || s.pitch > bltreg::kTiledPitchMax) [[unlikely]] return BltRule::Pitch;
  return BltRule::None;
}

uint32_t pitch_field(const BltSurface& s) {
  const int32_t value = s.tiling == BltTiling::Linear ? s.pitch : s.pitch / 4;
  return static_cast<uint32_t>(value) & 0xFFFFu;
}

BltRule check_base(const BltSurface& s) {
  if (s.address >= k4G) [[unlikely]] return BltRule::Address;
  if (s.tiling != BltTiling::Linear && (s.address % kTileBytes) != 0) [[unlikely]] return BltRule::TiledAddress;
  return BltRule::None;
}

// Section 4: the tiled bit means Y exactly when the operand's BCS_SWCTRL bit is set.
bool tiling_selected(BltTiling tiling, uint8_t swctrl, uint8_t bit) {
  if (tiling == BltTiling::Linear) return true;
  return (tiling == BltTiling::Y) == ((swctrl & bit) != 0);
}

bool surface_unused(const BltSurface& s) { return s.address == 0 && s.pitch == 0 && s.tiling == BltTiling::Linear; }
bool rect_zero(const BltRect& r) { return r.x1 == 0 && r.y1 == 0 && r.x2 == 0 && r.y2 == 0; }

// Inline data for the variable commands.
uint32_t mono_dwords(const BltOperands& o) {
  const uint64_t w = static_cast<uint64_t>(o.rect.width()), h = static_cast<uint64_t>(o.rect.height());
  const uint64_t line_bits = round_up(o.mono_source_offset + w, 16);   // 3.4: word aligned per scan line
  return round_up((line_bits * h + 31) / 32, 2);                        // whole quadwords
}
uint32_t glyph_dwords(const BltOperands& o) {
  const uint64_t w = static_cast<uint64_t>(o.rect.width()), h = static_cast<uint64_t>(o.rect.height());
  const uint64_t bytes = o.text_byte_packed ? h * ((w + 7) / 8) : (w * h + 7) / 8;
  return round_up((bytes + 3) / 4, 2);
}

BltRule check_options(const blt::BltCommandInfo& info, const Uses& u, const BltOperands& o) {
  const bool dst_address_used = u.br(9);
  const bool dst_pitch_used = u.control;
  if ((!dst_address_used && o.destination.address != 0) || (!dst_pitch_used && o.destination.pitch != 0)) [[unlikely]]
    return BltRule::UnusedOption;
  if (!u.xy && o.destination.tiling != BltTiling::Linear) [[unlikely]] return BltRule::TiledNotAllowed;
  if (!u.br(12) && !u.br(11) && !surface_unused(o.source)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.br(11) && o.source.pitch != 0) [[unlikely]] return BltRule::UnusedOption;
  if ((!u.colour_source || !u.xy) && o.source.tiling != BltTiling::Linear) [[unlikely]] return BltRule::TiledNotAllowed;
  if (!u.br(22) && !rect_zero(o.rect)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.br(23) && (o.rect.x2 != 0 || o.rect.y2 != 0)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.br(26) && (o.source_x != 0 || o.source_y != 0)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.br(14) && (o.width_bytes != 0 || o.height != 0)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.br(24) && !rect_zero(o.clip_rect)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.br(15) && !u.br(7) && o.pattern_address != 0) [[unlikely]] return BltRule::UnusedOption;
  if (!u.mono_pattern && o.mono_pattern != 0) [[unlikely]] return BltRule::UnusedOption;
  if ((!u.br(5) && o.setup_background != 0) || (!u.br(6) && o.setup_foreground != 0)) [[unlikely]] return BltRule::UnusedOption;
  if ((!u.br(16) && o.pattern_background != 0) || (!u.br(17) && o.pattern_foreground != 0)) [[unlikely]] return BltRule::UnusedOption;
  const bool source_colours = u.br(18) && !u.chroma;
  if (!source_colours && (o.source_background != 0 || o.source_foreground != 0)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.chroma && (o.chroma_low != 0 || o.chroma_high != 0 || o.chroma_mode != 0)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.mono_source && o.mono_source_offset != 0) [[unlikely]] return BltRule::UnusedOption;
  if (!u.fixed && o.fixed_pattern != 0) [[unlikely]] return BltRule::UnusedOption;
  if (!u.text && o.text_byte_packed) [[unlikely]] return BltRule::UnusedOption;
  if (!u.pattern() && (o.pattern_seed_x != 0 || o.pattern_seed_y != 0)) [[unlikely]] return BltRule::UnusedOption;
  if ((!u.xy || !u.control) && o.clip) [[unlikely]] return BltRule::UnusedOption;
  if (info.opcode != kOpSrcCopy && o.right_to_left) [[unlikely]] return BltRule::UnusedOption;
  const bool mono_pattern_command = u.mono_pattern || u.fixed;
  if (!mono_pattern_command && (o.solid_pattern || o.mono_pattern_transparent)) [[unlikely]] return BltRule::UnusedOption;
  if (!u.mono_source && !u.text && o.mono_source_transparent) [[unlikely]] return BltRule::UnusedOption;
  return BltRule::None;
}

BltRule check_values(const blt::BltCommandInfo& info, const Uses& u, const BltOperands& o) {
  if (u.control) {
    const BltRule r = check_pitch(o.destination, false);
    if (r != BltRule::None) [[unlikely]] return r;
  }
  if (u.br(9)) {
    const BltRule r = check_base(o.destination);
    if (r != BltRule::None) [[unlikely]] return r;
  }
  if (u.xy && !tiling_selected(o.destination.tiling, o.y_tiling, bltreg::kSwctrlDestinationY)) [[unlikely]] return BltRule::TilingSelect;
  if (u.br(11)) {
    const BltRule r = check_pitch(o.source, u.xy);
    if (r != BltRule::None) [[unlikely]] return r;
    if (!tiling_selected(o.source.tiling, o.y_tiling, bltreg::kSwctrlSourceY)) [[unlikely]] return BltRule::TilingSelect;
  }
  if (u.br(12)) {
    const BltRule r = check_base(o.source);
    if (r != BltRule::None) [[unlikely]] return r;
  }
  if (u.br(22)) {
    if (!fits16(o.rect.x1) || !fits16(o.rect.y1)) [[unlikely]] return BltRule::Coordinates;
  }
  if (u.br(23)) {
    if (!fits16(o.rect.x2) || !fits16(o.rect.y2)) [[unlikely]] return BltRule::Coordinates;
    if (o.rect.x2 <= o.rect.x1 || o.rect.y2 <= o.rect.y1) [[unlikely]] return BltRule::EmptyRectangle;
    if (info.opcode == kOpScanlines && o.rect.y2 != o.rect.y1 + 1) [[unlikely]] return BltRule::ScanLine;
  }
  if (u.br(26) && (!fits16(o.source_x) || !fits16(o.source_y))) [[unlikely]] return BltRule::Coordinates;
  if (u.br(24)) {
    const BltRect& c = o.clip_rect;
    const bool ok = c.x1 >= 0 && c.y1 >= 0 && c.x2 <= bltreg::kClipMax && c.y2 <= bltreg::kClipMax && c.x1 <= c.x2 && c.y1 <= c.y2;
    if (!ok) [[unlikely]] return BltRule::Clip;
  }
  if (u.br(14) && (o.width_bytes == 0 || o.width_bytes > 0x1FFFu || o.height == 0 || o.height > 0x1FFFu)) [[unlikely]] return BltRule::Size;
  if (u.br(15) || u.br(7)) {
    const uint64_t align = 64u * blt_depth_bytes(o.depth);
    if (o.pattern_address >= k4G) [[unlikely]] return BltRule::Address;
    if (o.pattern_address % align != 0) [[unlikely]] return BltRule::PatternAlignment;
  }
  if ((u.mono_pattern || u.fixed) && o.solid_pattern && o.mono_pattern_transparent) [[unlikely]] return BltRule::Transparency;
  if ((u.mono_source || u.text) && u.br(23) && o.rect.width() > bltreg::kMonoWidthMax) [[unlikely]] return BltRule::MonoWidth;
  if (o.mono_source_offset > 7 || o.pattern_seed_x > 7 || o.pattern_seed_y > 7) [[unlikely]] return BltRule::Seed;
  if (u.chroma && o.chroma_mode != 0) {
    const bool on = (o.chroma_mode & 1u) != 0 && o.chroma_mode <= 7;
    const bool destination_mode = o.chroma_mode == 5 || o.chroma_mode == 7;
    if (!on || (u.pattern_chroma && !destination_mode)) [[unlikely]] return BltRule::ChromaMode;
  }
  if (u.fixed) {
    uint64_t bits = 0;
    if (!blt_fixed_pattern_bits(o.fixed_pattern, &bits)) [[unlikely]] return BltRule::FixedPattern;
  }
  return BltRule::None;
}

uint32_t control_word(const BltOperands& o, const blt::BltCommandInfo& info) {
  uint32_t v = pitch_field(o.destination) | (uint32_t{o.rop} << 16) | (static_cast<uint32_t>(o.depth) << 24);
  v |= o.clip ? bltreg::kClipEnable : 0u;
  v |= (info.opcode == kOpSrcCopy && o.right_to_left) ? bltreg::kRightToLeft : 0u;
  v |= o.mono_source_transparent ? bltreg::kMonoSourceTransparent : 0u;
  v |= o.mono_pattern_transparent ? bltreg::kMonoPatternTransparent : 0u;
  v |= o.solid_pattern ? bltreg::kSolidPattern : 0u;
  return v;
}

uint32_t header_word(const blt::BltCommandInfo& info, const Uses& u, const BltOperands& o, uint32_t payload) {
  uint32_t h = info.header + payload;
  if (u.writes_colour) h |= bltreg::kWriteRgb | ((o.depth == BltDepth::Bpp32 && o.write_alpha) ? bltreg::kWriteAlpha : 0u);
  if (u.xy && o.destination.tiling != BltTiling::Linear) h |= bltreg::kDestinationTiled;
  if (u.colour_source && o.source.tiling != BltTiling::Linear) h |= bltreg::kSourceTiled;
  if (u.chroma) h |= uint32_t{o.chroma_mode} << 17;
  if (u.mono_source) h |= uint32_t{o.mono_source_offset} << 17;
  if (u.fixed) h |= uint32_t{o.fixed_pattern} << 15;
  if (u.text && o.text_byte_packed) h |= 1u << 16;
  if (u.pattern()) h |= (uint32_t{o.pattern_seed_x} << 12) | (uint32_t{o.pattern_seed_y} << 8);
  return h;
}

uint32_t field_word(uint8_t br, const Uses& u, const BltOperands& o, const blt::BltCommandInfo& info) {
  switch (br) {
    case 1:
    case 13: return control_word(o, info);
    case 5: return o.setup_background;
    case 6: return o.setup_foreground;
    case 7:
    case 15: return static_cast<uint32_t>(o.pattern_address);
    case 9: return static_cast<uint32_t>(o.destination.address);
    case 11: return pitch_field(o.source);
    case 12: return static_cast<uint32_t>(o.source.address);
    case 14: return (o.height << 16) | o.width_bytes;
    case 16: return o.pattern_background;
    case 17: return o.pattern_foreground;
    case 18: return u.chroma ? o.chroma_low : o.source_background;
    case 19: return u.chroma ? o.chroma_high : o.source_foreground;
    case 20: return static_cast<uint32_t>(o.mono_pattern);
    case 21: return static_cast<uint32_t>(o.mono_pattern >> 32);
    case 22: return pack(o.rect.y1, o.rect.x1);
    case 23: return pack(o.rect.y2, o.rect.x2);
    case 24: return pack(o.clip_rect.y1, o.clip_rect.x1);
    case 25: return pack(o.clip_rect.y2, o.clip_rect.x2);
    case 26: return pack(o.source_y, o.source_x);
    default: return 0;
  }
}

}  // namespace

const char* blt_rule_name(BltRule rule) {
  switch (rule) {
    case BltRule::None: return "none";
    case BltRule::UnknownCommand: return "unknown command";
    case BltRule::UnusedOption: return "a field the command does not have is set";
    case BltRule::Pitch: return "pitch";
    case BltRule::SourcePitch: return "colour source pitch not a multiple of 4";
    case BltRule::TiledAddress: return "tiled base not 4 KiB aligned";
    case BltRule::Address: return "address above 4 GiB";
    case BltRule::TiledNotAllowed: return "operand must be linear";
    case BltRule::TilingSelect: return "tiling does not match BCS_SWCTRL";
    case BltRule::Coordinates: return "coordinate outside 16 bits";
    case BltRule::EmptyRectangle: return "empty rectangle";
    case BltRule::ScanLine: return "not one scan line";
    case BltRule::Clip: return "clip rectangle";
    case BltRule::Size: return "width or height";
    case BltRule::PatternAlignment: return "pattern alignment";
    case BltRule::Transparency: return "mono pattern transparency with solid pattern";
    case BltRule::MonoWidth: return "mono source wider than 32745 pixels";
    case BltRule::Payload: return "inline data size";
    case BltRule::ChromaMode: return "chroma key mode";
    case BltRule::FixedPattern: return "reserved fixed pattern";
    case BltRule::Seed: return "seed or bit offset above 7";
    case BltRule::SetupMissing: return "setup state not loaded";
    case BltRule::NegativePitch: return "negative pitch with a pixel or text command";
    case BltRule::Bounds: return "outside the image";
    case BltRule::Overlap: return "overlapping copy needs a temporary surface";
  }
  return "?";
}

const blt::BltCommandInfo& blt_info(BltCommand command) {
  return blt::kBltCommands[static_cast<uint32_t>(command) % blt::kBltCommandCount];
}

uint32_t blt_dwords(BltCommand command, uint32_t payload) { return blt_info(command).dwords + payload; }

uint32_t blt_payload_dwords(BltCommand command, const BltOperands& operands) {
  const blt::BltCommandInfo& info = blt_info(command);
  const bool rect_ok = operands.rect.x2 > operands.rect.x1 && operands.rect.y2 > operands.rect.y1;
  switch (info.payload) {
    case blt::BltPayload::None: return 0;
    case blt::BltPayload::MonoSource: return rect_ok ? mono_dwords(operands) : 0;
    case blt::BltPayload::Glyphs: return rect_ok ? glyph_dwords(operands) : 0;
    case blt::BltPayload::ColourPattern: return 16u * blt_depth_bytes(operands.depth);   // 64 pixels
  }
  return 0;
}

bool blt_fixed_pattern_bits(uint8_t value, uint64_t* bits) {
  for (const blt::BltFixedPattern& p : blt::kBltFixedPatterns) {
    if (p.value != value) continue;
    uint64_t v = 0;
    for (uint32_t row = 0; row < 8; ++row) v |= uint64_t{p.rows[row]} << (8 * row);
    *bits = v;
    return true;
  }
  return false;
}

BltRule blt_check(BltCommand command, const BltOperands& operands, uint32_t payload_dwords) {
  if (static_cast<uint32_t>(command) >= blt::kBltCommandCount) [[unlikely]] return BltRule::UnknownCommand;
  const blt::BltCommandInfo& info = blt_info(command);
  const Uses u = uses_of(info);
  BltRule r = check_options(info, u, operands);
  if (r == BltRule::None) r = check_values(info, u, operands);
  if (r != BltRule::None) [[unlikely]] return r;
  const uint32_t want = blt_payload_dwords(command, operands);
  if (payload_dwords != want) [[unlikely]] return BltRule::Payload;
  // The length field (bits 7:0) must hold dwords - 2.
  if (info.dwords + payload_dwords - 2u > 0xFFu) [[unlikely]] return BltRule::Payload;
  return BltRule::None;
}

MemStatus emit_blt(IntelMemCommandWriter& w, BltCommand command, const BltOperands& operands, ArrayView<const uint32_t> payload,
                   BltRule* rule) {
  if (payload.size() > 0xFFu) [[unlikely]] {
    if (rule) *rule = BltRule::Payload;
    return MemStatus::BadArgument;
  }
  const uint32_t n = static_cast<uint32_t>(payload.size());
  const BltRule r = blt_check(command, operands, n);
  if (rule) *rule = r;
  if (r != BltRule::None) [[unlikely]] return MemStatus::BadArgument;
  const blt::BltCommandInfo& info = blt_info(command);
  if (!w.room(blt_dwords(command, n))) [[unlikely]] return MemStatus::NoSpace;
  const Uses u = uses_of(info);
  bool ok = w.emit(header_word(info, u, operands, n));
  for (uint32_t i = 0; i < info.field_count; ++i) ok = ok && w.emit(field_word(info.fields[i], u, operands, info));
  ok = ok && w.emit(payload);
  return ok ? MemStatus::Ok : MemStatus::NoSpace;
}

// ---------------------------------------------------------------- batches

namespace {

struct ElementForm {
  BltDepth depth = BltDepth::Bpp32;
  uint32_t scale = 1;   // 32-bit pixels per element
  bool ok = false;
};

ElementForm element_form(const BltImage& image) {
  ElementForm f;
  switch (image.element_bytes) {
    case 1: f.depth = BltDepth::Bpp8; f.ok = true; break;
    case 2:
      f.depth = image.depth16;
      f.ok = image.depth16 == BltDepth::Rgb565 || image.depth16 == BltDepth::Argb1555;
      break;
    case 4: f.ok = true; break;
    case 8: f.scale = 2; f.ok = true; break;
    case 16: f.scale = 4; f.ok = true; break;
    default: break;
  }
  return f;
}

bool image_ok(const BltImage& image) {
  if (image.surface.pitch <= 0 || image.width == 0 || image.height == 0 || !element_form(image).ok) return false;
  return uint64_t{image.width} * image.element_bytes <= static_cast<uint64_t>(image.surface.pitch);
}

bool inside(const BltImage& image, int64_t x1, int64_t y1, int64_t x2, int64_t y2) {
  return x1 >= 0 && y1 >= 0 && x2 > x1 && y2 > y1 && x2 <= image.width && y2 <= image.height;
}

// Moves the base to the tile (or, linear, the element) that holds (x, y) and gives the remaining offset, so that coordinates stay small
// (13.3: Mesa points the base at the tile containing the origin; tiled bases stay 4 KiB aligned).
void rebase(const BltImage& image, uint64_t x, uint64_t y, BltSurface* surface, uint32_t* rx, uint32_t* ry) {
  *surface = image.surface;
  const uint64_t pitch = static_cast<uint64_t>(image.surface.pitch);
  if (image.surface.tiling == BltTiling::Linear) {
    surface->address += y * pitch + x * image.element_bytes;
    *rx = 0;
    *ry = 0;
    return;
  }
  const uint64_t tile_width = image.surface.tiling == BltTiling::X ? 512 : 128;
  const uint64_t tile_height = image.surface.tiling == BltTiling::X ? 8 : 32;
  const uint64_t x_bytes = x * image.element_bytes;
  const uint64_t column = x_bytes / tile_width, row = y / tile_height;
  surface->address += row * tile_height * pitch + column * kTileBytes;
  *rx = static_cast<uint32_t>((x_bytes - column * tile_width) / image.element_bytes);
  *ry = static_cast<uint32_t>(y - row * tile_height);
}

// The bytes of a rectangle of a linear image, widened to whole 64-byte lines (rule 2 is about cache lines).
struct Span {
  uint64_t begin, end;
};
Span linear_span(const BltImage& image, int64_t x1, int64_t y1, int64_t x2, int64_t y2) {
  const uint64_t pitch = static_cast<uint64_t>(image.surface.pitch);
  const uint64_t b = image.surface.address + static_cast<uint64_t>(y1) * pitch + static_cast<uint64_t>(x1) * image.element_bytes;
  const uint64_t e = image.surface.address + static_cast<uint64_t>(y2 - 1) * pitch + static_cast<uint64_t>(x2) * image.element_bytes;
  return {b & ~uint64_t{63}, (e + 63) & ~uint64_t{63}};
}
Span image_span(const BltImage& image) {
  return {image.surface.address, image.surface.address + static_cast<uint64_t>(image.surface.pitch) * image.height};
}
bool spans_meet(Span a, Span b) { return a.begin < b.end && b.begin < a.end; }

constexpr uint32_t kZeroClip[3] = {0x40C00001u, 0, 0};   // XY_SETUP_CLIP_BLT with a zero rectangle (rule 7)

}  // namespace

MemStatus IntelGen6BltBatch::emit_flush_dw(const BltPostSync* post_sync) {
  uint32_t d[3] = {mi::kFlushDw3, 0, 0};
  if (post_sync) {
    if ((post_sync->address & 7u) != 0 || post_sync->address >= k4G) [[unlikely]] return MemStatus::BadArgument;
    d[0] |= mi::kFlushDwWriteImmediate;
    d[1] = static_cast<uint32_t>(post_sync->address) | mi::kFlushDwGgtt;
    d[2] = post_sync->value;
  }
  if (!w_.emit(ArrayView<const uint32_t>(d, 3))) [[unlikely]] return MemStatus::NoSpace;
  immediate_last_ = false;
  zero_clip_last_ = false;
  return MemStatus::Ok;
}

MemStatus IntelGen6BltBatch::select(uint8_t bits) {
  if (!w_.room(kSelectDwords)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = emit_flush_dw(nullptr);
  const uint32_t lri[3] = {mi::kLoadRegisterImm | 1u, bltreg::kSwctrl,
                           (uint32_t{bltreg::kSwctrlSourceY | bltreg::kSwctrlDestinationY} << 16) | bits};
  if (st == MemStatus::Ok && !w_.emit(ArrayView<const uint32_t>(lri, 3))) [[unlikely]] st = MemStatus::NoSpace;
  if (st == MemStatus::Ok) swctrl_ = bits;
  return st;
}

MemStatus IntelGen6BltBatch::command(BltCommand command, const BltOperands& operands, ArrayView<const uint32_t> payload, BltRule* rule) {
  auto refuse = [rule](BltRule r) {
    if (rule) *rule = r;
    return MemStatus::BadArgument;
  };
  if (static_cast<uint32_t>(command) >= blt::kBltCommandCount) [[unlikely]] return refuse(BltRule::UnknownCommand);
  const blt::BltCommandInfo& info = blt_info(command);
  const Uses u = uses_of(info);
  BltOperands o = operands;
  if (u.setup) {
    if (!setup_) [[unlikely]] return refuse(BltRule::SetupMissing);
    const bool pixel_or_text = info.opcode == kOpPixel || info.opcode == kOpText || info.opcode == kOpTextImmediate;
    if (pixel_or_text && setup_negative_pitch_) [[unlikely]] return refuse(BltRule::NegativePitch);
    o.destination.tiling = setup_tiling_;   // the setup state's destination
  }
  const bool loads_clip = u.br(24);
  if (o.clip && !loads_clip && !clip_) [[unlikely]] return refuse(BltRule::SetupMissing);

  // The BCS_SWCTRL bits this command needs; operands that are linear (or absent) keep the current bit.
  uint8_t want = swctrl_;
  if (u.xy && o.destination.tiling != BltTiling::Linear) {
    want = static_cast<uint8_t>(o.destination.tiling == BltTiling::Y ? (want | bltreg::kSwctrlDestinationY) : (want & ~bltreg::kSwctrlDestinationY));
  }
  if (u.colour_source && o.source.tiling != BltTiling::Linear) {
    want = static_cast<uint8_t>(o.source.tiling == BltTiling::Y ? (want | bltreg::kSwctrlSourceY) : (want & ~bltreg::kSwctrlSourceY));
  }
  o.y_tiling = want;
  if (payload.size() > 0xFFu) [[unlikely]] return refuse(BltRule::Payload);
  const BltRule r = blt_check(command, o, static_cast<uint32_t>(payload.size()));
  if (r != BltRule::None) [[unlikely]] return refuse(r);
  if (rule) *rule = BltRule::None;

  const bool self_copy = u.colour_source && u.xy && o.source.address == o.destination.address;
  const uint64_t need = (want != swctrl_ ? kSelectDwords : 0u) + blt_dwords(command, static_cast<uint32_t>(payload.size())) + (self_copy ? 3u : 0u);
  if (!w_.room(need)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = want != swctrl_ ? select(want) : MemStatus::Ok;
  if (st == MemStatus::Ok) st = emit_blt(w_, command, o, payload);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  ++commands_;
  immediate_last_ = info.variable;
  zero_clip_last_ = false;
  if (info.opcode == kOpSetup || info.opcode == kOpSetupMonoPattern) {
    setup_ = true;
    clip_ = true;
    setup_negative_pitch_ = o.destination.pitch < 0;
    setup_tiling_ = o.destination.tiling;
  } else if (info.opcode == kOpSetupClip) {
    clip_ = true;
  }
  if (self_copy) {
    if (!w_.emit(ArrayView<const uint32_t>(kZeroClip, 3))) [[unlikely]] return MemStatus::NoSpace;
    clip_ = false;   // the clip registers now hold the zero rectangle
    immediate_last_ = false;
    zero_clip_last_ = true;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen6BltBatch::fill(const BltImage& destination, const BltRect& rect, uint32_t colour, BltRule* rule) {
  auto refuse = [rule](BltRule r) {
    if (rule) *rule = r;
    return MemStatus::BadArgument;
  };
  if (!image_ok(destination) || !inside(destination, rect.x1, rect.y1, rect.x2, rect.y2)) [[unlikely]] return refuse(BltRule::Bounds);
  const ElementForm form = element_form(destination);
  const uint32_t bytes = blt_depth_bytes(form.depth);
  const uint32_t mask = bytes == 4 ? 0xFFFFFFFFu : (1u << (8 * bytes)) - 1u;
  const uint32_t chunk_x = bltreg::kChunk / form.scale;
  for (int64_t y = rect.y1; y < rect.y2; y += bltreg::kChunk) {
    const int64_t h = rect.y2 - y < bltreg::kChunk ? rect.y2 - y : bltreg::kChunk;
    for (int64_t x = rect.x1; x < rect.x2; x += chunk_x) {
      const int64_t wdt = rect.x2 - x < chunk_x ? rect.x2 - x : chunk_x;
      BltOperands o;
      uint32_t rx = 0, ry = 0;
      rebase(destination, static_cast<uint64_t>(x), static_cast<uint64_t>(y), &o.destination, &rx, &ry);
      o.depth = form.depth;
      o.rop = 0xF0;
      o.rect = {static_cast<int32_t>(rx * form.scale), static_cast<int32_t>(ry), static_cast<int32_t>((rx + wdt) * form.scale),
                static_cast<int32_t>(ry + h)};
      o.pattern_background = colour & mask;
      const MemStatus st = command(BltCommand::XyColorBlt, o, {}, rule);
      if (st != MemStatus::Ok) [[unlikely]] return st;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelGen6BltBatch::copy_direct(const BltImage& source, int32_t source_x, int32_t source_y, const BltImage& destination,
                                         const BltRect& rect, bool common_base, BltRule* rule) {
  const ElementForm form = element_form(destination);
  const bool same = common_base;
  const int64_t dx = int64_t{rect.x1} - source_x, dy = int64_t{rect.y1} - source_y;
  const int64_t width = rect.width(), height = rect.height();
  const int64_t chunk_x = bltreg::kChunk / form.scale, chunk_y = bltreg::kChunk;
  const int64_t columns = (width + chunk_x - 1) / chunk_x, rows = (height + chunk_y - 1) / chunk_y;
  // A self-copy keeps one base for source and destination (the engine picks the direction only then, rule 1) and walks the chunks
  // against the direction of the move, so that no chunk reads what an earlier one wrote.
  for (int64_t ri = 0; ri < rows; ++ri) {
    const int64_t r = (same && dy > 0) ? rows - 1 - ri : ri;
    for (int64_t ci = 0; ci < columns; ++ci) {
      const int64_t c = (same && dx > 0) ? columns - 1 - ci : ci;
      const int64_t off_x = c * chunk_x, off_y = r * chunk_y;
      const int64_t w = width - off_x < chunk_x ? width - off_x : chunk_x;
      const int64_t h = height - off_y < chunk_y ? height - off_y : chunk_y;
      const int64_t dst_x = rect.x1 + off_x, dst_y = rect.y1 + off_y, src_x = source_x + off_x, src_y = source_y + off_y;
      BltOperands o;
      o.depth = form.depth;
      o.rop = 0xCC;
      uint32_t drx = 0, dry = 0, srx = 0, sry = 0;
      if (same) {
        const int64_t ox = dst_x < src_x ? dst_x : src_x, oy = dst_y < src_y ? dst_y : src_y;
        rebase(destination, static_cast<uint64_t>(ox), static_cast<uint64_t>(oy), &o.destination, &drx, &dry);
        o.source = o.destination;
        srx = static_cast<uint32_t>(drx + (src_x - ox));
        sry = static_cast<uint32_t>(dry + (src_y - oy));
        drx = static_cast<uint32_t>(drx + (dst_x - ox));
        dry = static_cast<uint32_t>(dry + (dst_y - oy));
      } else {
        rebase(destination, static_cast<uint64_t>(dst_x), static_cast<uint64_t>(dst_y), &o.destination, &drx, &dry);
        rebase(source, static_cast<uint64_t>(src_x), static_cast<uint64_t>(src_y), &o.source, &srx, &sry);
      }
      o.rect = {static_cast<int32_t>(int64_t{drx} * form.scale), static_cast<int32_t>(dry),
                static_cast<int32_t>((int64_t{drx} + w) * form.scale), static_cast<int32_t>(int64_t{dry} + h)};
      if (int64_t{srx} * form.scale > bltreg::kCoordinateMax || int64_t{drx + w} * form.scale > bltreg::kCoordinateMax ||
          int64_t{dry} + h > bltreg::kCoordinateMax || int64_t{sry} + h > bltreg::kCoordinateMax) [[unlikely]] {
        if (rule) *rule = BltRule::Overlap;   // a self-copy whose two corners are too far apart for one base
        return MemStatus::BadArgument;
      }
      o.source_x = static_cast<int32_t>(srx * form.scale);
      o.source_y = static_cast<int32_t>(sry);
      const MemStatus st = command(BltCommand::XySrcCopyBlt, o, {}, rule);
      if (st != MemStatus::Ok) [[unlikely]] return st;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelGen6BltBatch::copy(const BltImage& source, int32_t source_x, int32_t source_y, const BltImage& destination,
                                  const BltRect& rect, const BltImage* temporary, BltRule* rule) {
  auto refuse = [rule](BltRule r) {
    if (rule) *rule = r;
    return MemStatus::BadArgument;
  };
  if (!image_ok(source) || !image_ok(destination) || source.element_bytes != destination.element_bytes) [[unlikely]]
    return refuse(BltRule::Bounds);
  if (!inside(destination, rect.x1, rect.y1, rect.x2, rect.y2) ||
      !inside(source, source_x, source_y, int64_t{source_x} + rect.width(), int64_t{source_y} + rect.height())) [[unlikely]]
    return refuse(BltRule::Bounds);
  const bool same = source.surface.address == destination.surface.address;
  if (same && (source.surface.pitch != destination.surface.pitch || source.surface.tiling != destination.surface.tiling)) [[unlikely]]
    return refuse(BltRule::Overlap);
  bool via_temporary = false;
  if (same) {
    const int64_t sx2 = int64_t{source_x} + rect.width(), sy2 = int64_t{source_y} + rect.height();
    bool overlap;
    if (destination.surface.tiling == BltTiling::Linear) {
      overlap = spans_meet(linear_span(source, source_x, source_y, sx2, sy2), linear_span(destination, rect.x1, rect.y1, rect.x2, rect.y2));
      // Rule 2: one base (given) and both pitches multiples of 64 bytes, otherwise through a temporary surface.
      via_temporary = overlap && (destination.surface.pitch % 64) != 0;
    } else {
      overlap = source_x < rect.x2 && rect.x1 < sx2 && source_y < rect.y2 && rect.y1 < sy2;
    }
    if (overlap && !via_temporary) {
      // One base must reach both corners of every chunk.
      const uint32_t scale = element_form(destination).scale;
      const int64_t span_x = (rect.x1 > source_x ? rect.x1 - source_x : source_x - rect.x1) + bltreg::kChunk / scale;
      const int64_t span_y = (rect.y1 > source_y ? rect.y1 - source_y : source_y - rect.y1) + bltreg::kChunk;
      const int64_t tile_slack_x = 512, tile_slack_y = 32;
      via_temporary = (span_x + tile_slack_x) * scale > bltreg::kCoordinateMax || span_y + tile_slack_y > bltreg::kCoordinateMax;
    }
    if (!overlap) {
      // Disjoint rectangles of one surface: an ordinary copy (the bases may then differ), then the zero clip of rule 7.
      MemStatus st = copy_direct(source, source_x, source_y, destination, rect, false, rule);
      if (st == MemStatus::Ok) st = zero_clip();
      return st;
    }
  } else if (spans_meet(image_span(source), image_span(destination))) {
    via_temporary = true;   // different bases over the same memory: the engine would not pick a direction (rule 1)
  }
  if (!via_temporary) {
    MemStatus st = copy_direct(source, source_x, source_y, destination, rect, same, rule);
    if (st == MemStatus::Ok && same) st = zero_clip();
    return st;
  }

  if (!temporary || !image_ok(*temporary) || temporary->element_bytes != destination.element_bytes ||
      temporary->width < rect.width() || temporary->height < rect.height() || spans_meet(image_span(*temporary), image_span(source)) ||
      spans_meet(image_span(*temporary), image_span(destination))) [[unlikely]]
    return refuse(BltRule::Overlap);
  const BltRect to_temporary = {0, 0, static_cast<int32_t>(rect.width()), static_cast<int32_t>(rect.height())};
  MemStatus st = copy_direct(source, source_x, source_y, *temporary, to_temporary, false, rule);
  if (st == MemStatus::Ok) st = flush();   // the second copy reads what the first wrote through the render cache (rule 5)
  if (st == MemStatus::Ok) st = copy_direct(*temporary, 0, 0, destination, rect, false, rule);
  if (st == MemStatus::Ok && same) st = zero_clip();
  return st;
}

MemStatus IntelGen6BltBatch::zero_clip() {
  if (zero_clip_last_) return MemStatus::Ok;   // the self-copy's command already emitted it
  if (!w_.emit(ArrayView<const uint32_t>(kZeroClip, 3))) [[unlikely]] return MemStatus::NoSpace;
  clip_ = false;
  immediate_last_ = false;
  zero_clip_last_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen6BltBatch::flush() {
  if (!w_.room(kFlushDwords)) [[unlikely]] return MemStatus::NoSpace;
  return emit_flush_dw(nullptr);
}

MemStatus IntelGen6BltBatch::finish(const BltPostSync* post_sync) {
  if (post_sync && ((post_sync->address & 7u) != 0 || post_sync->address >= k4G)) [[unlikely]] return MemStatus::BadArgument;
  if (!w_.room((swctrl_ != 0 ? kSelectDwords : 0u) + kFlushDwords)) [[unlikely]] return MemStatus::NoSpace;
  MemStatus st = swctrl_ != 0 ? select(0) : MemStatus::Ok;
  if (st == MemStatus::Ok) st = emit_flush_dw(post_sync);
  return st;
}

}  // namespace hardware::intel_gen6
