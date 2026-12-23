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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlane.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint32_t kKiB = 1024;

// Who may show a format (section 5.2 table). Indexed by PixelFormat.
enum FormatClass : uint8_t { kAll, kGen2Gen3, kGen4Up, kVlvChv, kGen4UpNoIvb };
struct FormatRow {
  uint8_t cpp;
  uint8_t field;      // DISP_FORMAT_MASK value
  FormatClass who;
};
constexpr FormatRow kFormats[] = {
    {1, 0x2, kAll},          // C8
    {2, 0x4, kGen2Gen3},     // Xrgb1555
    {2, 0x5, kAll},          // Rgb565
    {4, 0x6, kAll},          // Xrgb8888
    {4, 0xE, kGen4Up},       // Xbgr8888
    {4, 0x7, kVlvChv},       // Argb8888
    {4, 0xF, kVlvChv},       // Abgr8888
    {4, 0xA, kGen4Up},       // Xrgb2101010
    {4, 0x8, kGen4Up},       // Xbgr2101010
    {4, 0xB, kVlvChv},       // Argb2101010
    {4, 0x9, kVlvChv},       // Abgr2101010
    {8, 0xC, kGen4UpNoIvb},  // Xbgr16161616F
};
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == static_cast<size_t>(PixelFormat::Xbgr16161616F) + 1);

const FormatRow& format_row(PixelFormat format) {
  const size_t index = static_cast<size_t>(format);
  if (index >= sizeof(kFormats) / sizeof(kFormats[0])) [[unlikely]] return kFormats[0];
  return kFormats[index];
}

bool gen2_or_gen3(Platform p) { return is_gen2(p) || is_gen3(p); }
bool before_ironlake(Platform p) { return is_gmch(p) && !is_vlv_or_chv(p); }
bool hsw_or_bdw(Platform p) { return is_ddi(p); }
bool cherryview_pipe_b(Platform p, uint8_t pipe) { return p == Platform::Cherryview && pipe == kPipeB; }

bool is_multiple(uint32_t value, uint32_t alignment) { return alignment <= 1 || value % alignment == 0; }

// Gen2 to Gen4 have the pipe-select field (25:24) in DSPCNTR; Ironlake and later have the CSC enable in bit 24 instead (section 5.2).
bool has_plane_pipe_select(Platform p) { return before_ironlake(p); }

}  // namespace

uint8_t bytes_per_pixel(PixelFormat format) { return format_row(format).cpp; }

Optional<uint32_t> primary_format_bits(Platform platform, PixelFormat format) {
  const FormatRow& row = format_row(format);
  const bool gen4_up = !gen2_or_gen3(platform);
  bool ok = false;
  switch (row.who) {
    case kAll: ok = true; break;
    case kGen2Gen3: ok = gen2_or_gen3(platform); break;
    case kGen4Up: ok = gen4_up; break;
    case kVlvChv: ok = is_vlv_or_chv(platform); break;
    case kGen4UpNoIvb: ok = gen4_up && platform != Platform::IvyBridge; break;
  }
  if (!ok) return {};
  return reg::kDispFormatMask.place(row.field);
}

uint32_t max_primary_stride(Platform p, PixelFormat format, Tiling tiling) {
  const uint32_t cpp = bytes_per_pixel(format);
  const bool tiled = tiling == Tiling::X;
  auto min = [](uint32_t a, uint32_t b) { return a < b ? a : b; };
  if (is_gen2(p)) return 8 * kKiB;
  if (is_gen3(p)) return tiled ? 8 * kKiB : 16 * kKiB;
  if (hsw_or_bdw(p)) return min(8192 * cpp, 32 * kKiB);
  if (is_pch_split(p)) return tiled ? min(4096 * cpp, 32 * kKiB) : 32 * kKiB;   // Ironlake to Ivy Bridge
  return tiled ? min(4096 * cpp, 16 * kKiB) : 32 * kKiB;                          // Gen4, G4x, Valleyview, Cherryview
}

uint32_t primary_surface_alignment(Platform p, Tiling tiling, bool async_flip, bool vtd) {
  const bool vtd_platform = p == Platform::SandyBridge || p == Platform::IvyBridge || hsw_or_bdw(p);
  if (vtd && vtd_platform) return 256 * kKiB;
  if (gen2_or_gen3(p)) return 1;
  if (p == Platform::I965G || p == Platform::I965GM) return tiling == Tiling::X ? 4 * kKiB : 128 * kKiB;
  // G4x and Ironlake to Broadwell: 4 KiB, 256 KiB for asynchronous flips. Valleyview/Cherryview are not named in section 9; DSPSURF is
  // page aligned on every Gen4+ part (section 5.2 step 5), so they get 4 KiB (a decision of the status file).
  if (async_flip && (is_g4x(p) || is_pch_split(p))) return 256 * kKiB;
  return 4 * kKiB;
}

const char* plane_check_name(PlaneCheck check) {
  switch (check) {
    case PlaneCheck::Ok: return "ok";
    case PlaneCheck::NoSuchPlane: return "no such plane";
    case PlaneCheck::FormatUnsupported: return "format unsupported";
    case PlaneCheck::EmptyPlane: return "empty plane";
    case PlaneCheck::StrideTooLarge: return "stride too large";
    case PlaneCheck::StrideMisaligned: return "stride misaligned";
    case PlaneCheck::StrideTooSmall: return "stride too small";
    case PlaneCheck::SurfaceMisaligned: return "surface misaligned";
    case PlaneCheck::OffsetTooLarge: return "offset too large";
    case PlaneCheck::RotationUnsupported: return "rotation unsupported";
    case PlaneCheck::CscUnsupported: return "csc unsupported";
    case PlaneCheck::AsyncFlipUnsupported: return "async flip unsupported";
    case PlaneCheck::WindowUnsupported: return "window unsupported";
  }
  return "unknown";
}

PlaneCheck check_primary_plane(const Chip& chip, const PrimaryPlane& plane) {
  const Platform p = chip.platform;
  const uint8_t pipes = capabilities(chip).pipes;
  if (plane.plane >= pipes || plane.pipe >= pipes) [[unlikely]] return PlaneCheck::NoSuchPlane;
  if (plane.plane != plane.pipe && !gen2_or_gen3(p)) [[unlikely]] return PlaneCheck::NoSuchPlane;
  if (!primary_format_bits(p, plane.format)) [[unlikely]] return PlaneCheck::FormatUnsupported;
  if (plane.width == 0 || plane.height == 0) [[unlikely]] return PlaneCheck::EmptyPlane;
  const uint32_t cpp = bytes_per_pixel(plane.format);
  if (plane.stride > max_primary_stride(p, plane.format, plane.tiling)) [[unlikely]] return PlaneCheck::StrideTooLarge;
  const uint32_t stride_unit = plane.tiling == Tiling::X ? (is_gen2(p) ? 128u : 512u) : 64u;
  if (plane.stride == 0 || plane.stride % stride_unit != 0) [[unlikely]] return PlaneCheck::StrideMisaligned;
  if (static_cast<uint64_t>(plane.src_x) + plane.width > plane.stride / cpp) [[unlikely]] return PlaneCheck::StrideTooSmall;
  if (!is_multiple(plane.surface, primary_surface_alignment(p, plane.tiling, plane.async_flip, plane.vtd))) [[unlikely]] {
    return PlaneCheck::SurfaceMisaligned;
  }
  if ((plane.rotate_180 && gen2_or_gen3(p)) || (plane.reflect_x && !cherryview_pipe_b(p, plane.pipe))) [[unlikely]] {
    return PlaneCheck::RotationUnsupported;
  }
  if (plane.csc && !is_pch_split(p)) [[unlikely]] return PlaneCheck::CscUnsupported;
  if (plane.async_flip && !(is_g4x(p) || is_pch_split(p))) [[unlikely]] return PlaneCheck::AsyncFlipUnsupported;
  const bool window_plane = gen2_or_gen3(p) || cherryview_pipe_b(p, plane.pipe);
  if ((plane.dst_x | plane.dst_y) != 0 && !window_plane) [[unlikely]] return PlaneCheck::WindowUnsupported;
  // The offset registers (section 5.2 step 3): x up to 8191 and y up to 4095 on Haswell/Broadwell, 4095 each in the X-tiled tile
  // offset elsewhere; the whole byte offset of the last pixel must stay inside 32 bits of GGTT.
  const uint32_t last_x = static_cast<uint32_t>(plane.src_x) + plane.width - 1;
  const uint32_t last_y = static_cast<uint32_t>(plane.src_y) + plane.height - 1;
  if (hsw_or_bdw(p)) {
    if (last_x > 8191 || last_y > 4095) [[unlikely]] return PlaneCheck::OffsetTooLarge;
  } else if (!gen2_or_gen3(p) && plane.tiling == Tiling::X) {
    if (last_x > 4095 || last_y > 4095) [[unlikely]] return PlaneCheck::OffsetTooLarge;
  }
  const uint64_t end = static_cast<uint64_t>(plane.surface) + static_cast<uint64_t>(last_y) * plane.stride + static_cast<uint64_t>(last_x) * cpp;
  if (end > 0xFFFFFFFFull) [[unlikely]] return PlaneCheck::OffsetTooLarge;
  return PlaneCheck::Ok;
}

Optional<PrimaryPlaneRegisters> compute_primary_plane(const Chip& chip, const PrimaryPlane& plane, PlaneCheck* why) {
  const PlaneCheck check = check_primary_plane(chip, plane);
  if (why) *why = check;
  if (check != PlaneCheck::Ok) [[unlikely]] return {};
  const Platform p = chip.platform;
  const uint32_t cpp = bytes_per_pixel(plane.format);
  PrimaryPlaneRegisters r;
  // 1.
  r.dspstride = plane.stride;
  // 2.
  r.window = gen2_or_gen3(p) || cherryview_pipe_b(p, plane.pipe);
  r.position = (static_cast<uint32_t>(plane.dst_y) << 16) | plane.dst_x;
  r.size = (static_cast<uint32_t>(plane.height - 1) << 16) | static_cast<uint32_t>(plane.width - 1);
  // 3. With 180-degree rotation (or Cherryview's mirror) the offsets name the last pixel the plane reads, except on Haswell/Broadwell
  //    where the hardware does that itself (settled from the reference driver: see the status file).
  uint32_t x = plane.src_x, y = plane.src_y;
  if (!hsw_or_bdw(p)) {
    if (plane.rotate_180) {
      x += plane.width - 1u;
      y += plane.height - 1u;
    } else if (plane.reflect_x) {
      x += plane.width - 1u;
    }
  }
  const uint32_t linear = y * plane.stride + x * cpp;
  if (hsw_or_bdw(p)) {
    r.hsw_offset = true;
    r.dspoffset = (y << 16) | x;
    r.address = plane.surface;
  } else if (!gen2_or_gen3(p)) {
    r.offsets = true;
    r.dsplinoff = linear;
    r.dsptileoff = (y << 16) | x;
    r.address = plane.surface;
  } else {
    r.surface_register = false;
    r.address = plane.surface + linear;   // 5. Gen2/Gen3: DSPADDR = GGTT address + byte offset
  }
  // 4.
  uint32_t control = reg::kDispEnable | *primary_format_bits(p, plane.format);
  if (plane.tiling == Tiling::X && !gen2_or_gen3(p)) control |= reg::kDispTiled;
  if (plane.rotate_180) control |= reg::kDispRotate180;
  if (plane.reflect_x) control |= reg::kDispMirror;
  if (plane.gamma) control |= reg::kDispPipeGammaEnable;
  if (plane.csc) control |= reg::kDispPipeCscEnable;
  if (has_plane_pipe_select(p)) control |= reg::kDispPipeSelMask.place(plane.pipe);
  if (is_g4x(p) || p == Platform::Ironlake || p == Platform::SandyBridge || p == Platform::IvyBridge) control |= reg::kDispTrickleFeedDisable;
  if (plane.async_flip) control |= reg::kDispAsyncFlip;
  r.dspcntr = control;
  return r;
}

void write_primary_plane(const DisplayIo& io, uint8_t plane, const PrimaryPlaneRegisters& r) {
  io.write(reg::kDspstride, r.dspstride, plane);
  if (r.window) {
    if (cherryview_pipe_b(io.platform(), plane)) {
      io.write(reg::kPrimpos, r.position, plane);
      io.write(reg::kPrimsize, r.size, plane);
      io.write(reg::kPrimcnstalpha, 0, plane);
    } else {
      io.write(reg::kDsppos, r.position, plane);
      io.write(reg::kDspsize, r.size, plane);
    }
  }
  if (r.hsw_offset) io.write(reg::kDspoffset, r.dspoffset, plane);
  if (r.offsets) {
    io.write(reg::kDsplinoff, r.dsplinoff, plane);
    io.write(reg::kDsptileoff, r.dsptileoff, plane);
  }
  io.write(reg::kDspcntr, r.dspcntr, plane);
  io.write(r.surface_register ? reg::kDspsurf : reg::kDspaddr, r.address, plane);
}

DisplayStatus program_primary_plane(const DisplayIo& io, const PrimaryPlane& plane, PlaneCheck* why) {
  const Optional<PrimaryPlaneRegisters> registers = compute_primary_plane(io.chip(), plane, why);
  if (!registers) [[unlikely]] return DisplayStatus::InvalidArgument;
  write_primary_plane(io, plane.plane, *registers);
  return DisplayStatus::Ok;
}

void disable_primary_plane(const DisplayIo& io, uint8_t plane) {
  const Platform p = io.platform();
  uint32_t keep = reg::kDispPipeGammaEnable;
  if (has_plane_pipe_select(p)) keep |= reg::kDispPipeSelMask.mask();
  else if (is_pch_split(p)) keep |= reg::kDispPipeCscEnable;
  const uint32_t control = io.read(reg::kDspcntr, plane) & keep;
  io.write(reg::kDspcntr, control, plane);
  io.write(gen2_or_gen3(p) ? reg::kDspaddr : reg::kDspsurf, 0, plane);
}

// --- Cursor

uint32_t cursor_base_alignment(Platform p, bool vtd) {
  const bool vtd_platform = p == Platform::SandyBridge || p == Platform::IvyBridge || hsw_or_bdw(p);
  if (vtd && vtd_platform) return 64 * kKiB;
  switch (p) {
    case Platform::I845G:
    case Platform::I865G: return 32;
    case Platform::I830: return 16 * kKiB;
    case Platform::I85x: return 256;
    default: return 4 * kKiB;
  }
}

Optional<uint32_t> cursor_position(int32_t x, int32_t y) {
  const uint32_t ax = x < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(x)) : static_cast<uint32_t>(x);
  const uint32_t ay = y < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(y)) : static_cast<uint32_t>(y);
  if (ax > 0x7FFF || ay > 0x7FFF) [[unlikely]] return {};
  uint32_t value = reg::kCursorPosXMask.place(ax) | reg::kCursorPosYMask.place(ay);
  value |= x < 0 ? reg::kCursorPosXSign : 0u;
  value |= y < 0 ? reg::kCursorPosYSign : 0u;
  return value;
}

namespace {

bool cursor_has_pipe_select(Platform p) { return before_ironlake(p) && !is_g4x(p); }   // Gen2 to Gen4 except G4x
bool cursor_has_fbc_ctl(Platform p) { return p == Platform::IvyBridge || hsw_or_bdw(p); }

uint32_t square_mode(uint16_t width) {
  switch (width) {
    case 64: return reg::kMcursorMode64ArgbAx;
    case 128: return reg::kMcursorMode128ArgbAx;
    case 256: return reg::kMcursorMode256ArgbAx;
    default: return 0;
  }
}

}  // namespace

uint32_t i845_cursor_stride(uint16_t width) {
  const uint32_t bytes = static_cast<uint32_t>(width) * 4u;
  for (uint32_t stride = 256; stride <= 2048; stride <<= 1) {
    if (bytes <= stride) return stride;
  }
  return 0;
}

namespace {

// CURSOR_STRIDE(stride) = ffs(stride) - 9 for the 845 strides 256, 512, 1024, 2048.
Optional<uint32_t> i845_stride_code(uint32_t stride) {
  switch (stride) {
    case 256: return 0u;
    case 512: return 1u;
    case 1024: return 2u;
    case 2048: return 3u;
    default: return {};
  }
}

}  // namespace

CursorCheck check_cursor(const Chip& chip, const Cursor& cursor) {
  const Platform p = chip.platform;
  const Capabilities caps = capabilities(chip);
  if (cursor.pipe >= caps.pipes) [[unlikely]] return CursorCheck::NoSuchPipe;
  if (caps.cursor == CursorType::I845) {
    const bool width_ok = p == Platform::I845G ? cursor.width == 64 : (cursor.width >= 64 && cursor.width <= 512 && cursor.width % 64 == 0);
    if (!width_ok || cursor.height < 1 || cursor.height > 1023 || !i845_stride_code(i845_cursor_stride(cursor.width))) [[unlikely]] {
      return CursorCheck::BadSize;
    }
    if (cursor.rotate_180) [[unlikely]] return CursorCheck::RotationUnsupported;
  } else {
    if (square_mode(cursor.width) == 0 || cursor.width > caps.cursor_max) [[unlikely]] return CursorCheck::BadSize;
    const bool square = cursor.height == cursor.width;
    const bool short_ok = cursor_has_fbc_ctl(p) && cursor.height >= 8 && cursor.height <= cursor.width;
    if (!square && !short_ok) [[unlikely]] return CursorCheck::BadSize;
    if (cursor.rotate_180 && (is_gen2(p) || is_gen3(p))) [[unlikely]] return CursorCheck::RotationUnsupported;
  }
  if (cursor.csc && !is_pch_split(p)) [[unlikely]] return CursorCheck::CscUnsupported;
  if (!is_multiple(cursor.base, cursor_base_alignment(p, cursor.vtd))) [[unlikely]] return CursorCheck::BaseMisaligned;
  if (!cursor_position(cursor.x, cursor.y)) [[unlikely]] return CursorCheck::PositionOutOfRange;
  return CursorCheck::Ok;
}

Optional<CursorRegisters> compute_cursor(const Chip& chip, const Cursor& cursor, CursorCheck* why) {
  const CursorCheck check = check_cursor(chip, cursor);
  if (why) *why = check;
  if (check != CursorCheck::Ok) [[unlikely]] return {};
  const Platform p = chip.platform;
  CursorRegisters r;
  r.curpos = *cursor_position(cursor.x, cursor.y);
  r.curbase = cursor.base;
  if (capabilities(chip).cursor == CursorType::I845) {
    r.i845 = true;
    r.curcntr = reg::kCursorEnable | reg::kCursorFormatArgb | reg::kCursorStrideMask.place(*i845_stride_code(i845_cursor_stride(cursor.width))) |
                (cursor.gamma ? reg::kCursorPipeGammaEnable : 0u);
    r.cursize = reg::kCursorHeightMask.place(cursor.height) | reg::kCursorWidthMask.place(cursor.width);
    return r;
  }
  uint32_t control = square_mode(cursor.width);
  if (cursor_has_pipe_select(p)) control |= reg::kMcursorPipeSelMask.place(cursor.pipe);
  if (cursor.gamma) control |= reg::kMcursorPipeGammaEnable;
  if (cursor.csc) control |= reg::kMcursorPipeCscEnable;
  if (p == Platform::SandyBridge || p == Platform::IvyBridge) control |= reg::kMcursorTrickleFeedDisable;
  if (cursor.rotate_180) {
    control |= reg::kMcursorRotate180;
    // GMCH platforms read a rotated cursor from its last pixel; Ironlake and later do that themselves (settled from the reference
    // driver: see the status file).
    if (is_gmch(p)) r.curbase = cursor.base + (static_cast<uint32_t>(cursor.width) * cursor.height - 1u) * 4u;
  }
  r.curcntr = control;
  if (cursor_has_fbc_ctl(p)) {
    r.fbc_ctl = true;
    r.cur_fbc_ctl = cursor.height != cursor.width ? (reg::kCurFbcEn | reg::kCurFbcHeightMask.place(cursor.height - 1u)) : 0u;
  }
  return r;
}

void write_cursor(const DisplayIo& io, uint8_t pipe, const CursorRegisters& r) {
  if (r.i845) {
    io.write(reg::kCurcntr, 0, pipe);
    io.write(reg::kCurbase, r.curbase, pipe);
    io.write(reg::kCursize, r.cursize, pipe);
    io.write(reg::kCurpos, r.curpos, pipe);
    io.write(reg::kCurcntr, r.curcntr, pipe);
    return;
  }
  if (r.fbc_ctl) io.write(reg::kCurFbcCtl, r.cur_fbc_ctl, pipe);
  io.write(reg::kCurcntr, r.curcntr, pipe);
  io.write(reg::kCurpos, r.curpos, pipe);
  io.write(reg::kCurbase, r.curbase, pipe);
}

DisplayStatus program_cursor(const DisplayIo& io, const Cursor& cursor, CursorCheck* why) {
  const Optional<CursorRegisters> registers = compute_cursor(io.chip(), cursor, why);
  if (!registers) [[unlikely]] return DisplayStatus::InvalidArgument;
  write_cursor(io, cursor.pipe, *registers);
  return DisplayStatus::Ok;
}

DisplayStatus move_cursor(const DisplayIo& io, uint8_t pipe, int32_t x, int32_t y) {
  if (pipe >= capabilities(io.chip()).pipes) [[unlikely]] return DisplayStatus::InvalidArgument;
  const Optional<uint32_t> position = cursor_position(x, y);
  if (!position) [[unlikely]] return DisplayStatus::InvalidArgument;
  io.write(reg::kCurpos, *position, pipe);
  if (capabilities(io.chip()).cursor != CursorType::I845) io.write(reg::kCurbase, io.read(reg::kCurbase, pipe), pipe);
  return DisplayStatus::Ok;
}

void disable_cursor(const DisplayIo& io, uint8_t pipe) {
  if (capabilities(io.chip()).cursor == CursorType::I845) {
    io.write(reg::kCurcntr, 0, pipe);
    return;
  }
  if (cursor_has_fbc_ctl(io.platform())) io.write(reg::kCurFbcCtl, 0, pipe);
  io.write(reg::kCurcntr, 0, pipe);
  io.write(reg::kCurbase, 0, pipe);
}

// --- Scan-line evasion

Optional<EvasionWindow> evasion_window(uint32_t clock_khz, uint32_t htotal, uint32_t vblank_start, bool interlace) {
  if (clock_khz == 0 || htotal == 0 || vblank_start == 0) [[unlikely]] return {};
  // Lines in 100 microseconds: 100 us * clock / htotal = clock_khz * 100 / (htotal * 1000), rounded up, at least one.
  const uint64_t numerator = static_cast<uint64_t>(clock_khz) * 100u;
  const uint64_t denominator = static_cast<uint64_t>(htotal) * 1000u;
  uint32_t lines = static_cast<uint32_t>((numerator + denominator - 1) / denominator);
  lines = lines == 0 ? 1 : lines;
  // PIPEDSL counts the lines of one field in an interlaced mode.
  const uint32_t start = interlace ? (vblank_start + 1) / 2 : vblank_start;
  EvasionWindow window;
  window.lines = lines;
  window.first_line = start > lines ? start - lines : 0;
  window.last_line = start;
  return window;
}

DisplayStatus evade_vblank(const DisplayIo& io, uint8_t pipe, bool pipe_running, const EvasionWindow& window,
                           IDisplayCriticalSection* section, uint64_t timeout_us, uint64_t poll_us) {
  auto inside = [&]() {
    const uint32_t line = reg::kPipedslLineMask.take(io.read(reg::kPipedsl, pipe));
    return line >= window.first_line && line <= window.last_line;
  };
  if (!pipe_running) {
    if (section) section->enter();
    return DisplayStatus::Ok;
  }
  const uint64_t start = io.time().now_us();
  for (;;) {
    if (section) section->enter();
    if (!inside()) return DisplayStatus::Ok;
    if (section) section->leave();
    if (io.time().now_us() - start >= timeout_us) [[unlikely]] return DisplayStatus::Timeout;
    io.delay_us(poll_us);
  }
}

}  // namespace hardware::intel_display_legacy
