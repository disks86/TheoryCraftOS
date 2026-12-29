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


// What the Gen8 driver instance needs of its video engines (docs/Hardware/Intel/Gen8Broadwell.md 13, 15.3): the interface between
// IntelGen8Instance and IntelGen8VideoDevice, so that the parts of the unit that never decode (and their tests) do not link the
// stream parsers. The registration passes gen8_make_video (IntelGen8Video.hpp) as the instance's factory.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/VideoCodec/IVideoCodecDevice.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen8 {

class IntelGen8Gt;

class IIntelGen8VideoPart : public IVideoCodecDevice {
 public:
  // 15.3: before the GT's suspend (a picture in progress ends, new ones are refused) and after its resume.
  virtual void suspend() = 0;
  virtual void resume() = 0;
  virtual bool open() const = 0;

 protected:
  constexpr IIntelGen8VideoPart() = default;
  ~IIntelGen8VideoPart() = default;
};

// Made after the GT is up, on the GT it serves; initialize() is called by the instance. Null when memory runs out.
using Gen8VideoFactory = UniquePointer<IIntelGen8VideoPart> (*)(allocators::IAllocator& allocator, IntelGen8Gt& gt);

}  // namespace hardware::intel_gen8
