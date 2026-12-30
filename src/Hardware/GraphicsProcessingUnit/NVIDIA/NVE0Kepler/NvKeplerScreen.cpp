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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerScreen.hpp"

namespace hardware::nv_kepler {

bool NvKeplerScreen::initialize() {
  return parked([this] { return gpu_.initialize(); });
}

bool NvKeplerScreen::set_mode(uint32_t index) {
  return parked([this, index] { return gpu_.set_mode(index); });
}

bool NvKeplerScreen::refresh_connectors() {
  return parked([this] { return mon_.refresh_connectors(); });
}

bool NvKeplerScreen::set_refresh(uint32_t connector, uint32_t refresh_millihz) {
  return parked([this, connector, refresh_millihz] { return mon_.set_refresh(connector, refresh_millihz); });
}

bool NvKeplerScreen::set_display_mode(uint32_t connector, uint32_t width, uint32_t height) {
  return parked([this, connector, width, height] { return mon_.set_display_mode(connector, width, height); });
}

bool NvKeplerScreen::apply_layout(const ScanoutPlacement* placements, uint32_t count, uint32_t desktop_width, uint32_t desktop_height) {
  return parked([this, placements, count, desktop_width, desktop_height] {
    return mon_.apply_layout(placements, count, desktop_width, desktop_height);
  });
}

}  // namespace hardware::nv_kepler
