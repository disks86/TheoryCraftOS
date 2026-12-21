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
#include "Graphics/Graphics3D/ShownPicture.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"

// How a picture gets into a window (win32k installs it; the kernel's OpenGL presents through it): rows top first, R, G, B, A bytes. False if the window
// does not take it (the program then shows it itself).
namespace process::windowsabi {

using GlWindowPresent = bool (*)(uint64_t window, ConstByteView rgba, uint32_t width, uint32_t height);
void set_gl_window_present(GlWindowPresent present);
GlWindowPresent gl_window_present();
// The same for a frame that is a picture on the graphics device (graphics::ShownPicture): the window shows it from there. False if it does not (the frame then
// comes through gl_window_present).
using GlWindowPresentPicture = bool (*)(uint64_t pid, uint64_t window, const SharedPointer<graphics::ShownPicture>& picture);
void set_gl_window_present_picture(GlWindowPresentPicture present);
GlWindowPresentPicture gl_window_present_picture();

}  // namespace process::windowsabi
