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

#include "GraphicsConsole.hpp"

void GraphicsConsole::attach(hardware::IGraphicsProcessingUnit* gpu) {
  gpu_ = gpu;
  col_ = row_ = top_row_ = 0;
  cols_ = rows_ = 0;
  if (!gpu_) return;
  cols_ = gpu_->width() / gpu_->glyph_width();
  rows_ = gpu_->height() / gpu_->glyph_height();
  if (!cols_ || !rows_) {
    gpu_ = nullptr;
    return;
  }
  remembered_ = uint64_t{cols_} * rows_ <= kMaxCells;
  clear_cells();
  gpu_->clear(kBackground);
  pending_ = true;
}

void GraphicsConsole::show_banner(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height) {
  if (!gpu_ || !width || !height || pixels.size() < uint64_t{width} * height) return;
  const uint32_t gh = gpu_->glyph_height();
  const uint32_t banner_rows = (height + gh - 1) / gh + 1;   // a row of air under it
  if (banner_rows >= rows_ || width > gpu_->width()) return;   // no room for text beside it: leave the screen as it is
  clear_cells();
  gpu_->clear(kBackground);
  gpu_->blit(0, 0, width, height, pixels.data(), width);
  top_row_ = row_ = banner_rows;
  col_ = 0;
  pending_ = true;
}

void GraphicsConsole::new_line() {
  col_ = 0;
  if (++row_ < rows_) return;
  row_ = rows_ - 1;
  scroll();
}

void GraphicsConsole::draw_cell(uint32_t col, uint32_t row, uint32_t cell) {
  const char c = cell ? char(cell & 0xFF) : ' ';
  gpu_->draw_char(col * gpu_->glyph_width(), row * gpu_->glyph_height(), c, cell >> 8, kBackground);
  pending_ = true;
}

// Moves the text below the banner up by one row.
void GraphicsConsole::scroll() {
  if (remembered_) {
    for (uint32_t row = top_row_; row < rows_; ++row) {
      const ArrayView<uint32_t> shown = cell_row(row);
      const ArrayView<uint32_t> below = row + 1 < rows_ ? cell_row(row + 1) : ArrayView<uint32_t>();
      for (uint32_t col = 0; col < cols_; ++col) {
        const uint32_t cell = below.empty() ? 0 : below[col];
        if (shown[col] == cell) continue;
        shown[col] = cell;
        draw_cell(col, row, cell);
      }
    }
    return;
  }
  const uint32_t gh = gpu_->glyph_height();
  gpu_->copy_rect(0, (top_row_ + 1) * gh, 0, top_row_ * gh, gpu_->width(), (rows_ - 1 - top_row_) * gh);
  gpu_->fill_rect(0, (rows_ - 1) * gh, gpu_->width(), gh, kBackground);
  pending_ = true;
}

void GraphicsConsole::put(char c) {
  if (!gpu_) return;
  if (c == '\r') return;
  if (c == '\n') {
    new_line();
    return;
  }
  if (col_ == cols_) new_line();
  const uint32_t color = (foreground_ ? foreground_ : kForeground) & 0xFFFFFF;
  const uint32_t cell = c == ' ' ? 0 : color << 8 | uint8_t(c);
  draw_cell(col_, row_, cell);
  if (remembered_) cell_row(row_)[col_] = cell;
  ++col_;
}
