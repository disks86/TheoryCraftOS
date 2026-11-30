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

// A picture a 3D program shows in a window of the desktop, kept on the graphics device: an image of its own that the program's frames are copied into with the
// GPU, and that the desktop draws where the window is (IRenderer2D::draw_device_image_scaled) - the pixels never pass through the CPU. Shared between the
// program's side (the OpenGL window surface, which copies each frame into it and reads it back when the CPU needs the front buffer) and the window system (the
// window pictures of win32k); the image goes with the last of them.
#pragma once
#include <stdint.h>
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"

namespace graphics {

struct ShownPicture {
  ShownPicture(IGraphicsDevice& owner, IImage* picture, uint32_t w, uint32_t h) : device(owner), image(picture), width(w), height(h) {}
  ~ShownPicture() {
    if (image) device.destroy_image(image);
  }
  ShownPicture(const ShownPicture&) = delete;
  ShownPicture& operator=(const ShownPicture&) = delete;

  IGraphicsDevice& device;
  IImage* image;      // (B8G8R8A8Unorm, sampled: never null while the picture lives)
  uint32_t width, height;
  bool rows_up = true;      // the image's first row is the picture's bottom one (OpenGL's order)
  bool opaque = false;      // the alpha channel means nothing (a window without one): the picture is opaque
};

}  // namespace graphics
