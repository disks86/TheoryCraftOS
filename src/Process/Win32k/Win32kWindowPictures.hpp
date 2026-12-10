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
// Everything named *_locked is called with the system lock held; draw_lent and read_refused are called without it. The table is in Dxg/DxgWindowPictures.cpp; a build without the Direct3D services has the fallbacks of
// Win32kWindowPicturesFallback.cpp (no window ever has a picture).
#pragma once
#include <stdint.h>
#include "Graphics/Graphics3D/ShownPicture.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"

namespace graphics {
class IRenderer2D;
}
namespace dxgk {
class ExportedAllocation;
class Kernel;
}

namespace process::win32k::pictures {

// The desktop draws a window's picture in three steps, and only the first and the last with the system lock: the drawing waits for the graphics device, which
// may be busy for a tenth of a second with another program's work, and every wait of every Windows program goes through that lock.
//
// What lend_locked hands out: the window's picture (kept alive by the references here, whatever the program does meanwhile) and where it shows - the window's
// client area, in pixels of the window's surface.
struct Lent {
  SharedPointer<dxgk::ExportedAllocation> image;      // a Direct3D program's picture, with `kernel`
  SharedPointer<graphics::ShownPicture> shown;        // an OpenGL program's
  dxgk::Kernel* kernel = nullptr;                     // (the system's: it lives as long as the system)
  int32_t left = 0, top = 0;
  uint32_t width = 0, height = 0;
  bool rgba = false;        // the image's bytes are R, G, B, A
  bool covers = false;      // it hides all of the surface, which then need not be drawn
  bool valid() const { return image || shown; }
};
// The picture of top-level window `top`, whose surface is surface_w x surface_h pixels. False: it has none (the surface is all there is to draw).
bool lend_locked(uint32_t top, uint32_t surface_w, uint32_t surface_h, Lent* out);
// Draws a lent picture over the client area, where the window's surface is drawn at (x, y) one pixel to one. Called WITHOUT the system lock.
// Yes: drawn. NotYet: its first frame has not been drawn yet (the surface as it is, meanwhile). Refused: this renderer cannot take it where it is (it draws
// with the CPU, or on another device); the caller then says so with read_refused.
enum class Drawn : uint8_t { Yes, NotYet, Refused };
Drawn draw_lent(const Lent& lent, graphics::IRenderer2D& renderer, int32_t x, int32_t y);
// The renderer did not take the picture lent for `top`: it is read into the surface, and the window has none until its next present. Called WITHOUT the
// system lock: the pixels are read from the device first, then the lock is taken to put them into the surface. Nothing is put there when the window has
// another picture by then.
void read_refused(uint32_t top, const Lent& lent);
// The window's picture, if it has one, goes into its surface, and the window has none from now on (GDI is about to draw on the surface or read it; the
// desktop has to resample it).
void materialize_locked(uint32_t top);
// The top-level windows whose picture has a new frame since the last call (at most tops.size(); the others are reported by the next call). Pictures of
// windows that are gone, hidden or no longer plain leave: at most gone.size() of them are named in `gone` (`*gone_count` of them; the others by the next
// call), and the caller reads each with read_gone once it has let go of the system lock.
struct Gone {
  uint32_t top = 0;      // the top-level window it lay over
  Lent lent;             // its image (no place: it is not drawn)
};
uint32_t take_changed_locked(ArrayView<uint32_t> tops, ArrayView<Gone> gone, uint32_t* gone_count);
// What a picture that left showed last goes into its window's surface, if the window still has one, and the picture is dropped. Called WITHOUT the system
// lock, like read_refused: the pixels are read from the device first. Nothing happens when the window was presented into again meanwhile. The caller tells
// the desktop that the surface of `gone.top` changed.
void read_gone(const Gone& gone);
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
