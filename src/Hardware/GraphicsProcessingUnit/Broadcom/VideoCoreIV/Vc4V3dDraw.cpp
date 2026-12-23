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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dDraw.hpp"

namespace hardware::vc4_v3d {

const char* draw_split_error_name(DrawSplitError error) {
  switch (error) {
    case DrawSplitError::None: return "none";
    case DrawSplitError::BadMode: return "unknown primitive mode";
    case DrawSplitError::NotSplittable: return "fan or line loop beyond 65535 vertices";
    case DrawSplitError::Overflow: return "vertex range past 32 bits";
  }
  return "unknown";
}

namespace {

// Vertices of the smallest drawable primitive, and for lists the vertices per primitive, by mode.
constexpr uint8_t kMinimum[7] = {1, 2, 2, 2, 3, 3, 3};
constexpr uint8_t kListStep[7] = {1, 2, 0, 0, 3, 0, 0};
constexpr uint8_t kStripOverlap[7] = {0, 0, 0, 1, 0, 2, 0};

}  // namespace

Vc4V3dArraySplitter::Vc4V3dArraySplitter(Primitive mode, uint32_t first, uint32_t count) : mode_(mode) {
  const uint32_t m = static_cast<uint32_t>(mode);
  if (m > static_cast<uint32_t>(Primitive::TriangleFan)) [[unlikely]] {
    error_ = DrawSplitError::BadMode;
    done_ = true;
    return;
  }
  if (uint64_t{first} + count > (uint64_t{1} << 32)) [[unlikely]] {
    error_ = DrawSplitError::Overflow;
    done_ = true;
    return;
  }
  if (count < kMinimum[m]) {   // nothing to draw
    done_ = true;
    return;
  }
  step_ = kListStep[m];
  overlap_ = kStripOverlap[m];
  const uint32_t drawn = step_ ? count - count % step_ : count;
  position_ = first;
  end_ = uint64_t{first} + drawn;
  if (mode == Primitive::LineLoop && count == 2) {
    pair_ = true;
    pieces_ = 1;
    return;
  }
  if (end_ <= kMaxArrayVertex) {
    single_ = true;
    pieces_ = 1;
    return;
  }
  if (mode == Primitive::TriangleFan || mode == Primitive::LineLoop) [[unlikely]] {
    error_ = DrawSplitError::NotSplittable;
    done_ = true;
    return;
  }
  if (step_) {
    piece_limit_ = kMaxArrayVertex - kMaxArrayVertex % step_;
    pieces_ = static_cast<uint32_t>((drawn + piece_limit_ - 1) / piece_limit_);
  } else {
    // A triangle strip's pieces advance by an even count (limit - 2), so every piece starts on an even vertex and keeps the winding.
    piece_limit_ = overlap_ == 2 ? kMaxArrayVertex - 1 : kMaxArrayVertex;
    const uint64_t advance = piece_limit_ - overlap_;
    pieces_ = drawn <= piece_limit_ ? 1 : static_cast<uint32_t>(1 + (drawn - piece_limit_ + advance - 1) / advance);
  }
}

bool Vc4V3dArraySplitter::next(DrawPiece* out) {
  if (done_) return false;
  DrawPiece piece;
  piece.mode = mode_;
  if (pair_) {
    piece.mode = Primitive::Lines;
    piece.rebase = static_cast<uint32_t>(position_);
    piece.count = 4;
    piece.line_loop_pair = true;
    done_ = true;
    *out = piece;
    return true;
  }
  if (single_) {
    piece.first = static_cast<uint32_t>(position_);
    piece.count = static_cast<uint32_t>(end_ - position_);
    done_ = true;
    *out = piece;
    return true;
  }
  const uint64_t remaining = end_ - position_;
  const uint32_t n = remaining < piece_limit_ ? static_cast<uint32_t>(remaining) : piece_limit_;
  piece.rebase = static_cast<uint32_t>(position_);
  piece.count = n;
  if (position_ + n >= end_) {
    done_ = true;
  } else {
    position_ += n - overlap_;
  }
  *out = piece;
  return true;
}

}  // namespace hardware::vc4_v3d
