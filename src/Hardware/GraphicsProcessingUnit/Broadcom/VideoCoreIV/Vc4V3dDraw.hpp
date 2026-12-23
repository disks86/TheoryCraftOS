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

// The draw workarounds of section 16 (docs/Hardware/Broadcom/VideoCoreIV.md) for the draws the unit builds itself:
//  - GFXH-515 / SW-5891: an array draw is emitted with 16-bit indices inside the hardware, so first + count must stay within 65535. A larger draw
//    is cut into pieces of whole primitives, each drawn from vertex 0 with its attributes rebased to the piece's first vertex (address + rebase *
//    stride: a new shader record per piece). Strips overlap their pieces (one vertex for line strips, two for triangle strips, with every piece of
//    a triangle strip starting on an even vertex so the winding stays). A fan or a line loop cannot be cut this way (every piece needs the first
//    vertex): one beyond the limit is refused (NotSplittable).
//  - (Mesa) a LINE_LOOP of exactly two vertices draws nothing: it becomes an indexed LINES draw of the indices 0, 1, 1, 0 (the line forward and
//    back), with the attributes rebased to its first vertex.
//  - HW-2116: a job is ended (flushed) before kMaxDrawsPerJob draws; (Mesa) also once the buffers it uses exceed kJobFlushBytes (JobBudget).
// Incomplete trailing primitives are dropped, as GL drops them; a draw too short for one primitive yields no piece.
#pragma once
#include <stdint.h>

namespace hardware::vc4_v3d {

inline constexpr uint32_t kMaxDrawsPerJob = 0x1ef0;          // HW-2116: 7920
inline constexpr uint32_t kMaxArrayVertex = 65535;           // GFXH-515: first + count <= 65535
inline constexpr uint64_t kJobFlushBytes = 128ull << 20;     // (Mesa) flush once the job's buffers pass 128 MiB
// The 8-bit indices of the two-vertex line loop.
inline constexpr uint8_t kLineLoopPairIndices[4] = {0, 1, 1, 0};

// The primitive modes of the draw packets (Packets.md enum).
enum class Primitive : uint8_t { Points = 0, Lines = 1, LineLoop = 2, LineStrip = 3, Triangles = 4, TriangleStrip = 5, TriangleFan = 6 };

struct DrawPiece {
  Primitive mode = Primitive::Triangles;
  uint32_t rebase = 0;     // vertex index added to every attribute address (times its stride)
  uint32_t first = 0;      // the array draw's first vertex (after the rebase)
  uint32_t count = 0;
  bool line_loop_pair = false;   // draw kLineLoopPairIndices as indexed LINES (8-bit, maximum index 1) instead of an array draw
};

enum class DrawSplitError : uint8_t { None, BadMode, NotSplittable, Overflow };
const char* draw_split_error_name(DrawSplitError error);

// Walks the pieces of one array draw: while (splitter.next(&piece)) emit(piece); then check error().
class Vc4V3dArraySplitter {
 public:
  Vc4V3dArraySplitter(Primitive mode, uint32_t first, uint32_t count);
  [[nodiscard]] bool next(DrawPiece* out);
  DrawSplitError error() const { return error_; }
  // Pieces the draw takes (0 when it draws nothing or is refused).
  uint32_t pieces() const { return pieces_; }

 private:
  Primitive mode_;
  uint64_t position_ = 0, end_ = 0;   // vertex indices of the original draw
  uint32_t step_ = 0;                 // vertices per primitive of a list; 0 for strips
  uint32_t overlap_ = 0;              // strips: vertices a piece shares with the next
  uint32_t piece_limit_ = 0;
  uint32_t pieces_ = 0;
  bool single_ = false, done_ = false, pair_ = false;
  DrawSplitError error_ = DrawSplitError::None;
};

// HW-2116 and the 128 MiB rule: what one job may still take.
class Vc4V3dJobBudget {
 public:
  // Whether `draws` more draws using `bytes` more buffer memory fit; the first draws of an empty job always fit whatever their size, and a job
  // whose buffers are past kJobFlushBytes takes nothing more.
  bool fits(uint32_t draws, uint64_t bytes) const {
    if (draws_ == 0 && bytes_ == 0) return draws <= kMaxDrawsPerJob;
    return draws <= kMaxDrawsPerJob - draws_ && bytes_ <= kJobFlushBytes && bytes <= kJobFlushBytes - bytes_;
  }
  void add(uint32_t draws, uint64_t bytes) {
    draws_ += draws;
    bytes_ = bytes > ~uint64_t{0} - bytes_ ? ~uint64_t{0} : bytes_ + bytes;
  }
  void reset() { draws_ = 0, bytes_ = 0; }
  uint32_t draws() const { return draws_; }
  uint64_t bytes() const { return bytes_; }

 private:
  uint32_t draws_ = 0;
  uint64_t bytes_ = 0;
};

}  // namespace hardware::vc4_v3d
