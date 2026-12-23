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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Overlay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_nv30 {

namespace pv = nv_evo::nv04::pvideo;

Nv30Status Nv30Overlay::init() {
  if (!chip_.has_overlay) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (bar0_.read32(pv::kStop) == 0xffffffffu) [[unlikely]] {
    return Nv30Status::NoDevice;
  }
  bar0_.write32(pv::kIntrEn, 0);
  pvideo_.hide();
  initialized_ = true;
  visible_ = false;
  return Nv30Status::Ok;
}

Nv30Status Nv30Overlay::show(const nv_evo::NvEvoOverlayFrame& frame) {
  if (!chip_.has_overlay || !initialized_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  if (pvideo_.show(frame) != nv_evo::NvEvoStatus::Ok) [[unlikely]] {
    return Nv30Status::BadArgument;
  }
  frame_ = frame;
  visible_ = true;
  return Nv30Status::Ok;
}

Nv30Status Nv30Overlay::hide() {
  if (!initialized_) [[unlikely]] {
    return Nv30Status::Unsupported;
  }
  pvideo_.hide();
  visible_ = false;
  return Nv30Status::Ok;
}

Nv30Status Nv30Overlay::suspend() {
  if (!initialized_) {
    return Nv30Status::Ok;   // nothing was set up: nothing to keep
  }
  resume_visible_ = visible_;
  pvideo_.hide();
  visible_ = false;
  return Nv30Status::Ok;
}

Nv30Status Nv30Overlay::resume() {
  if (!initialized_) {
    return Nv30Status::Ok;
  }
  const Nv30Status s = init();
  if (s != Nv30Status::Ok || !resume_visible_) {
    return s;
  }
  resume_visible_ = false;
  return show(frame_);
}

}  // namespace hardware::nv_nv30
