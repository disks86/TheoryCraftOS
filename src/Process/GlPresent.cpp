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
#include "Process/GlPresent.hpp"

namespace process::windowsabi {

namespace {
GlWindowPresent g_present = nullptr;
GlWindowPresentPicture g_present_picture = nullptr;
}  // namespace

void set_gl_window_present(GlWindowPresent present) { g_present = present; }
GlWindowPresent gl_window_present() { return g_present; }
void set_gl_window_present_picture(GlWindowPresentPicture present) { g_present_picture = present; }
GlWindowPresentPicture gl_window_present_picture() { return g_present_picture; }

}  // namespace process::windowsabi
