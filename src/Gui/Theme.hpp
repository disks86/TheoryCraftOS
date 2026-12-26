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

// Colors (0xAARRGGBB) of the classic "gray window" look.
#pragma once
#include <stdint.h>

namespace gui {

struct Theme {
  uint32_t desktop = 0xFF008080;
  uint32_t desktop_text = 0xFF40A0A0;  // text drawn straight on the desktop (its pair): quiet, a watermark
  uint32_t face = 0xFFC0C0C0;       // window and button surface
  uint32_t highlight = 0xFFFFFFFF;  // bevel, lit edge
  uint32_t light = 0xFFDFDFDF;      // bevel, inner lit edge
  uint32_t shadow = 0xFF808080;     // bevel, inner dark edge
  uint32_t dark = 0xFF404040;       // bevel, outer dark edge
  uint32_t text = 0xFF000000;
  uint32_t disabled_text = 0xFF808080;
  uint32_t field = 0xFFFFFFFF;      // text box and list background
  uint32_t selection = 0xFF000080;
  uint32_t selection_text = 0xFFFFFFFF;
  uint32_t title = 0xFF000080;
  uint32_t title_text = 0xFFFFFFFF;
  uint32_t inactive_title = 0xFF808080;
  uint32_t inactive_title_text = 0xFFC0C0C0;
  // The badge of a message, by its kind, each with the colour of the symbol on it. The symbol tells the kinds apart; the colour only adds to it.
  uint32_t information = 0xFF1565C0;
  uint32_t information_text = 0xFFFFFFFF;
  uint32_t warning = 0xFFF9C02D;
  uint32_t warning_text = 0xFF000000;
  uint32_t error = 0xFFC62828;
  uint32_t error_text = 0xFFFFFFFF;
};

// The colors of the dark look: the same pairs as above, dark surfaces with light text.
inline Theme dark_theme() {
  Theme t;
  t.desktop = 0xFF18242E;
  t.desktop_text = 0xFF2C4458;
  t.face = 0xFF2C2C2C;
  t.highlight = 0xFF5A5A5A;
  t.light = 0xFF444444;
  t.shadow = 0xFF1E1E1E;
  t.dark = 0xFF101010;
  t.text = 0xFFE6E6E6;
  t.disabled_text = 0xFF8C8C8C;
  t.field = 0xFF1E1E1E;
  t.selection = 0xFF2D6BB5;
  t.selection_text = 0xFFFFFFFF;
  t.title = 0xFF1E3A5F;
  t.title_text = 0xFFFFFFFF;
  t.inactive_title = 0xFF3A3A3A;
  t.inactive_title_text = 0xFFB4B4B4;
  t.information = 0xFF1E66C1;
  t.information_text = 0xFFFFFFFF;
  t.warning = 0xFFD9A400;
  t.warning_text = 0xFF000000;
  t.error = 0xFFC62828;
  t.error_text = 0xFFFFFFFF;
  return t;
}

}  // namespace gui
