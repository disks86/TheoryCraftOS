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

// Primary planes (docs/Hardware/Intel/DisplayLegacy.md section 5.2 with the surface rules of section 9), cursors (5.4) and the
// scan-line evasion that makes an update of several double-buffered registers land in one frame (6.1).
//
// Each plane has a pure part (check_*, compute_*: the register values of a plane state, or why the hardware cannot show it) and a
// writing part (program_*, disable_*) that writes the values in the order of the document. Plane i is the primary plane of pipe i,
// except on Gen2/Gen3, where `pipe` may name the other pipe (the plane-to-pipe swap of section 3.2 through DISP_PIPE_SEL).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

// The primary plane formats of section 5.2 (memory order of the DRM fourcc names: x8r8g8b8 is B, G, R, X in memory).
enum class PixelFormat : uint8_t {
  C8,              // 8-bit indexed (palette)
  Xrgb1555,        // BGRX555: Gen2, Gen3
  Rgb565,          // BGRX565: all
  Xrgb8888,        // BGRX888: all
  Xbgr8888,        // RGBX888: Gen4 and later
  Argb8888,        // BGRA888: Valleyview, Cherryview
  Abgr8888,        // RGBA888: Valleyview, Cherryview
  Xrgb2101010,     // BGRX101010: Gen4 and later
  Xbgr2101010,     // RGBX101010: Gen4 and later
  Argb2101010,     // BGRA101010: Valleyview, Cherryview
  Abgr2101010,     // RGBA101010: Valleyview, Cherryview
  Xbgr16161616F,   // RGBX161616 half float: Gen4 and later except Ivy Bridge
};

enum class Tiling : uint8_t { Linear, X };

[[nodiscard]] uint8_t bytes_per_pixel(PixelFormat format);
// The DSPCNTR format field (29:26 in place) of `format` on `platform`, or empty when the platform's primary planes cannot show it.
[[nodiscard]] Optional<uint32_t> primary_format_bits(Platform platform, PixelFormat format);
// Section 5.2 "Limits": the largest stride in bytes of a primary plane.
[[nodiscard]] uint32_t max_primary_stride(Platform platform, PixelFormat format, Tiling tiling);
// Section 9: the alignment of the surface address in the GGTT (1: none). `async_flip` for planes used for asynchronous flips (G4x and
// later), `vtd` when an IOMMU translates display accesses (Sandy Bridge to Broadwell).
[[nodiscard]] uint32_t primary_surface_alignment(Platform platform, Tiling tiling, bool async_flip, bool vtd);

struct PrimaryPlane {
  uint8_t plane = 0;             // A, B, C (one per pipe)
  uint8_t pipe = 0;              // the pipe it feeds (Gen2/Gen3 may swap; must equal `plane` from Gen4 on)
  PixelFormat format = PixelFormat::Xrgb8888;
  Tiling tiling = Tiling::Linear;
  uint32_t surface = 0;          // GGTT address of the buffer's first byte
  uint32_t stride = 0;           // bytes
  uint16_t src_x = 0, src_y = 0; // first pixel shown, inside the buffer
  uint16_t width = 0, height = 0;
  uint16_t dst_x = 0, dst_y = 0; // window position inside the pipe (Gen2/Gen3 and Cherryview pipe B only; 0 elsewhere)
  bool rotate_180 = false;       // Gen4 and later
  bool reflect_x = false;        // Cherryview pipe B only
  bool gamma = true;             // through the pipe's gamma (DISP_PIPE_GAMMA_ENABLE)
  bool csc = false;              // through the pipe CSC (Ironlake and later)
  bool async_flip = false;       // latch at once instead of at the next vertical blank
  bool vtd = false;              // an IOMMU translates display accesses (alignment rule of section 9)
};

enum class PlaneCheck : uint8_t {
  Ok,
  NoSuchPlane,          // plane or pipe index the platform does not have, or a swap the platform cannot do
  FormatUnsupported,
  EmptyPlane,           // width or height 0
  StrideTooLarge,
  StrideMisaligned,     // not a multiple of 64 (X-tiled: of the tile width)
  StrideTooSmall,       // a line of the plane does not fit in the stride
  SurfaceMisaligned,
  OffsetTooLarge,       // the source offset does not fit the offset registers
  RotationUnsupported,
  CscUnsupported,
  AsyncFlipUnsupported, // before G4x, or on a tiling the platform cannot flip asynchronously
  WindowUnsupported,    // a window position on a plane that always covers the pipe
};

[[nodiscard]] const char* plane_check_name(PlaneCheck check);

// The register values of a primary plane (section 5.2 steps 1 to 5).
struct PrimaryPlaneRegisters {
  uint32_t dspcntr = 0;
  uint32_t dspstride = 0;
  bool window = false;          // Gen2/Gen3: DSPPOS and DSPSIZE; Cherryview pipe B: PRIMPOS, PRIMSIZE, PRIMCNSTALPHA
  uint32_t position = 0;
  uint32_t size = 0;
  bool offsets = false;         // Gen4 to Ivy Bridge, Valleyview, Cherryview: DSPLINOFF and DSPTILEOFF
  uint32_t dsplinoff = 0;
  uint32_t dsptileoff = 0;
  bool hsw_offset = false;      // Haswell, Broadwell: DSPOFFSET
  uint32_t dspoffset = 0;
  bool surface_register = true; // Gen4 and later: DSPSURF; Gen2/Gen3: DSPADDR
  uint32_t address = 0;         // the arming write's value
};

[[nodiscard]] PlaneCheck check_primary_plane(const Chip& chip, const PrimaryPlane& plane);
// The values for a plane that check_primary_plane() accepted (empty otherwise, with *why set when given).
[[nodiscard]] Optional<PrimaryPlaneRegisters> compute_primary_plane(const Chip& chip, const PrimaryPlane& plane, PlaneCheck* why = nullptr);
// Writes a computed plane in the order of section 5.2; the surface write arms it.
void write_primary_plane(const DisplayIo& io, uint8_t plane, const PrimaryPlaneRegisters& registers);
// Checks, computes and writes. InvalidArgument when the check fails (the plane is left as it was).
[[nodiscard]] DisplayStatus program_primary_plane(const DisplayIo& io, const PrimaryPlane& plane, PlaneCheck* why = nullptr);
// Section 5.2 "Disable": DSPCNTR keeps only its gamma, CSC and pipe-select bits, then the surface register is written 0 to arm it.
void disable_primary_plane(const DisplayIo& io, uint8_t plane);

// --- Cursor (section 5.4)

struct Cursor {
  uint8_t pipe = 0;
  uint32_t base = 0;            // GGTT address, or the bus address on the platforms of Capabilities::cursor_needs_physical
  uint16_t width = 64;          // square cursors: 64, 128 or 256 (the image is width x width ARGB8888)
  uint16_t height = 64;         // 845 type: 1 to 1023; square: the width, or (Ivy Bridge, Haswell, Broadwell) 8 to the width
  int32_t x = 0, y = 0;         // position of the top-left pixel on the pipe, may be negative
  bool rotate_180 = false;      // square cursors on Gen4 and later
  bool gamma = true;
  bool csc = false;             // Ironlake and later
  bool vtd = false;
};

enum class CursorCheck : uint8_t {
  Ok,
  NoSuchPipe,
  BadSize,
  BaseMisaligned,
  PositionOutOfRange,   // |x| or |y| above the 15-bit magnitude
  RotationUnsupported,
  CscUnsupported,
};

struct CursorRegisters {
  bool i845 = false;            // 845 type: CURSIZE and the off-first rule
  uint32_t curcntr = 0;
  uint32_t curbase = 0;
  uint32_t curpos = 0;
  uint32_t cursize = 0;         // 845 type only
  bool fbc_ctl = false;         // Ivy Bridge, Haswell, Broadwell: CUR_FBC_CTL is written first
  uint32_t cur_fbc_ctl = 0;
};

[[nodiscard]] uint32_t cursor_base_alignment(Platform platform, bool vtd);
// The 845-type cursor image stride: the smallest of 256, 512, 1024 and 2048 bytes that holds a line of `width` ARGB pixels (0 if none
// does). The caller lays the image out with this stride; square cursors use width * 4.
[[nodiscard]] uint32_t i845_cursor_stride(uint16_t width);
// CURPOS in sign-magnitude form (bits 14:0 |x|, 15 sign of x, 30:16 |y|, 31 sign of y). Empty when a magnitude exceeds 15 bits.
[[nodiscard]] Optional<uint32_t> cursor_position(int32_t x, int32_t y);
[[nodiscard]] CursorCheck check_cursor(const Chip& chip, const Cursor& cursor);
[[nodiscard]] Optional<CursorRegisters> compute_cursor(const Chip& chip, const Cursor& cursor, CursorCheck* why = nullptr);
// The full update of section 5.4. 845 type: CURCNTR 0, CURBASE, CURSIZE, CURPOS, CURCNTR. Square: (CUR_FBC_CTL,) CURCNTR, CURPOS,
// CURBASE.
void write_cursor(const DisplayIo& io, uint8_t pipe, const CursorRegisters& registers);
[[nodiscard]] DisplayStatus program_cursor(const DisplayIo& io, const Cursor& cursor, CursorCheck* why = nullptr);
// A move: CURPOS alone on the 845 type; CURPOS and CURBASE (rewritten with its current value, which arms the move) on the others.
[[nodiscard]] DisplayStatus move_cursor(const DisplayIo& io, uint8_t pipe, int32_t x, int32_t y);
// Off: 845 type CURCNTR 0; square (CUR_FBC_CTL 0,) CURCNTR 0, CURBASE 0 to arm.
void disable_cursor(const DisplayIo& io, uint8_t pipe);

// --- Scan-line evasion (section 6.1)

// The lines before the start of vertical blank in which an update could straddle the latch point: about 100 microseconds of lines,
// at least one. `vblank_start` and `vtotal` are frame lines of the mode; interlaced modes count field lines.
struct EvasionWindow {
  uint32_t first_line = 0;      // window is [first_line, last_line] (PIPEDSL values)
  uint32_t last_line = 0;
  uint32_t lines = 0;
};
[[nodiscard]] Optional<EvasionWindow> evasion_window(uint32_t clock_khz, uint32_t htotal, uint32_t vblank_start, bool interlace);

// The section the atomic update runs in: entered with the scan line outside the window and left after the last write. In the kernel
// it masks interrupts on this CPU (and keeps it from being preempted); host tests pass a recorder.
class IDisplayCriticalSection {
 public:
  virtual void enter() = 0;
  virtual void leave() = 0;

 protected:
  constexpr IDisplayCriticalSection() = default;
  ~IDisplayCriticalSection() = default;
};

// Waits (polling PIPEDSL every `poll_us`, outside the critical section) until the scan line of `pipe` is outside the window, enters
// the critical section, reads the line once more and returns Ok inside it; the caller writes and then calls section->leave(). A pipe
// that is not running needs no evasion: Ok at once (still inside the section). Timeout after `timeout_us` with the section left.
// Without a section (nullptr) the same waits run and the caller must make sure nothing delays the writes.
[[nodiscard]] DisplayStatus evade_vblank(const DisplayIo& io, uint8_t pipe, bool pipe_running, const EvasionWindow& window,
                                         IDisplayCriticalSection* section, uint64_t timeout_us = 100000, uint64_t poll_us = 20);

// evade_vblank(), then `writes()`, then leave. Returns the evasion status; on Timeout nothing was written.
template <typename Writes>
[[nodiscard]] DisplayStatus update_evading_vblank(const DisplayIo& io, uint8_t pipe, bool pipe_running, const EvasionWindow& window,
                                                  IDisplayCriticalSection* section, Writes&& writes) {
  const DisplayStatus status = evade_vblank(io, pipe, pipe_running, window, section);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  writes();
  if (section) section->leave();
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
