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

// Window pictures without the Direct3D services (a host test of the window manager or of GDI alone): no window has one. Weak, so that the table of
// Dxg/DxgWindowPictures.cpp takes their place wherever it is linked.
#include "Process/Win32k/Win32kWindowPictures.hpp"

#define TCOS_WEAK __attribute__((weak))

namespace process::win32k::pictures {

TCOS_WEAK bool present_shown_locked(uint64_t pid, uint32_t window, const SharedPointer<graphics::ShownPicture>& picture) {
  (void)pid, (void)window, (void)picture;
  return false;
}

TCOS_WEAK bool lend_locked(uint32_t top, uint32_t surface_w, uint32_t surface_h, Lent* out) {
  (void)top, (void)surface_w, (void)surface_h, (void)out;
  return false;
}
TCOS_WEAK Drawn draw_lent(const Lent& lent, graphics::IRenderer2D& renderer, int32_t x, int32_t y) {
  (void)lent, (void)renderer, (void)x, (void)y;
  return Drawn::Refused;
}
TCOS_WEAK void read_refused(uint32_t top, const Lent& lent) { (void)top, (void)lent; }
TCOS_WEAK void materialize_locked(uint32_t top) { (void)top; }
TCOS_WEAK uint32_t take_changed_locked(ArrayView<uint32_t> tops, ArrayView<Gone> gone, uint32_t* gone_count) {
  (void)tops, (void)gone;
  *gone_count = 0;
  return 0;
}
TCOS_WEAK void read_gone(const Gone& gone) { (void)gone; }
TCOS_WEAK void process_exited_locked(uint64_t pid) { (void)pid; }
TCOS_WEAK Counts counts() { return Counts(); }

}  // namespace process::win32k::pictures
