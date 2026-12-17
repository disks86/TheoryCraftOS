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

#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Utility/ArrayView.hpp"

// A scrolling text console drawn through an IGraphicsProcessingUnit. It only
// uses the GPU interface (glyphs, fill and copy), so it works with every GPU
// class, including the UEFI framebuffer fallback.
// It remembers the text it shows, and scrolls by drawing the characters that change: moving the picture would read it back from video memory, which no
// cache helps with. On a real machine each line that way took about a second.
class GraphicsConsole {
 public:
  // Starts (or restarts after a mode change) on `gpu` with a cleared screen.
  void attach(hardware::IGraphicsProcessingUnit* gpu);
  bool attached() const { return gpu_ != nullptr; }

  void put(char c);
  // Draws a picture (0xAARRGGBB, alpha ignored, `width` pixels a row) at the top left and keeps the text below it: the cursor goes to the
  // first row under the picture and scrolling leaves the picture alone. attach() takes the picture away again.
  void show_banner(ArrayView<const uint32_t> pixels, uint32_t width, uint32_t height);
  // Text color for what is put next (0x00RRGGBB); 0 restores the default.
  void set_foreground(uint32_t color) { foreground_ = color; }
  // Shows what has been drawn since the last flush, on GPUs that need telling. With nothing new it leaves the GPU alone: presenting takes the screen back from
  // a 3D image that has it (virtio-gpu), and the console is flushed whenever its lock is let go, also after output that never comes here (the debug console).
  void flush() {
    if (gpu_ && pending_) {
      pending_ = false;
      gpu_->present();
    }
  }
  // See IGraphicsProcessingUnit::take_over_for_panic.
  void take_over_for_panic() {
    if (gpu_) gpu_->take_over_for_panic();
  }

 private:
  void new_line();
  void scroll();
  void clear_cells() { ArrayView<uint32_t>(cells_, kMaxCells).fill(0); }
  ArrayView<uint32_t> cell_row(uint32_t row) { return ArrayView<uint32_t>(cells_, kMaxCells).subview(uint64_t{row} * cols_, cols_); }
  void draw_cell(uint32_t col, uint32_t row, uint32_t cell);

  static constexpr uint32_t kMaxCells = 480 * 135;   // 3840x2160 with the 8x16 font; a larger screen is scrolled by the GPU class's copy
  static constexpr uint32_t kForeground = 0xE0E0E0;
  static constexpr uint32_t kBackground = 0x101018;

  hardware::IGraphicsProcessingUnit* gpu_ = nullptr;
  uint32_t foreground_ = 0;   // 0: the default (every member starts as zero, so that the cells take no room in the kernel's file)
  uint32_t cols_ = 0, rows_ = 0, col_ = 0, row_ = 0;
  uint32_t top_row_ = 0;   // the first row text goes to (below the banner)
  bool pending_ = false;   // something was drawn that the next flush has to show
  bool remembered_ = false;   // the screen fits cells_
  uint32_t cells_[kMaxCells] = {};   // what each place shows: the colour << 8 | the character, 0 for nothing (static: a panic scrolls too)
};
