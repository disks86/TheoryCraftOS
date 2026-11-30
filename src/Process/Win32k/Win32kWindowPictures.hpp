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

// Window pictures: what a Direct3D program presents into a window of the desktop, kept on the GPU. The program's swap chain copies each frame into an image
// of its own - the window's picture - with the GPU and tells win32k of it (D3DKMTPresent with kPresentTcosPicture, Dxg/DxgWork.cpp); the desktop then draws
// that image over the window's client area where it is (IRenderer2D::draw_device_image) instead of reading the frame back into the window's surface and
// uploading it again. The surface still holds what GDI drew: when GDI draws on, or reads, a window that has a picture, the picture is first read into the
// surface once (materialize_locked) and the window goes on without one until the next present, so the two kinds of drawing mix as they do on Windows.
//
// Everything here is called with the system lock held. The table is in Dxg/DxgWindowPictures.cpp; a build without the Direct3D services has the fallbacks of
// Win32kWindowPicturesFallback.cpp (no window ever has a picture).
#pragma once
#include <stdint.h>
#include "Graphics/Graphics3D/ShownPicture.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"

namespace graphics {
class IRenderer2D;
}

namespace process::win32k::pictures {

// Draws the picture of top-level window `top` for the desktop: over the window's client area, where the window's surface (surface_w x surface_h pixels) is
// drawn at (x, y) one pixel to one. The desktop asks twice: before it draws the surface (Pass::Alone: the picture is drawn only if it hides all of the
// surface, which then need not be drawn - *covers) and, when it did not, after (Pass::Over). True: the window has a picture this renderer takes (drawn, or
// in Pass::Alone left for the second pass). False: it has none, or the renderer cannot take it - it has then been read into the surface, which the caller
// draws as ever -, or its first frame has not been drawn yet.
enum class Pass : uint8_t { Alone, Over };
bool draw_locked(uint32_t top, graphics::IRenderer2D& renderer, int32_t x, int32_t y, uint32_t surface_w, uint32_t surface_h, Pass pass, bool* covers);
// The window's picture, if it has one, goes into its surface, and the window has none from now on (GDI is about to draw on the surface or read it; the
// desktop has to resample it).
void materialize_locked(uint32_t top);
// The top-level windows whose picture has a new frame since the last call (at most tops.size(); the others are reported by the next call). Pictures of
// windows that are gone, hidden or no longer plain are dropped here.
uint32_t take_changed_locked(ArrayView<uint32_t> tops);
// The frame an OpenGL program swapped into `window` is `picture`, on the graphics device: the window's picture from now on (until its next frame, or until
// GDI needs the surface). False when the window cannot show one - it is not a plain window of the desktop, or the table is full -: the program's frame then
// comes as pixels.
bool present_shown_locked(uint64_t pid, uint32_t window, const SharedPointer<graphics::ShownPicture>& picture);
// A process went: its pictures go (before the kernel closes the process).
void process_exited_locked(uint64_t pid);

// How the desktop showed the pictures so far: drawn where they are, or read into the surface first.
struct Counts {
  uint64_t in_place = 0, from_cpu = 0;
};
Counts counts();

}  // namespace process::win32k::pictures
