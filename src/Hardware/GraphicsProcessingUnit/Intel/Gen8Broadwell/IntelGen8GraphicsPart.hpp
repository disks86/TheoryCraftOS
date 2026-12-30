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

// What the Gen8 driver instance needs of its 3D device (docs/Hardware/Intel/Gen8Broadwell.md 11, 15.3; contract 4.3): the interface
// between IntelGen8Instance and IntelGen8GraphicsDevice, so that the parts of the unit that never draw (and their tests) do not link the
// EU shader back end. The registration passes gen8_make_graphics (IntelGen8GraphicsDevice.hpp) as the instance's factory.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Graphics/Graphics3D/IGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen8 {

class IntelGen8Gt;

class IIntelGen8GraphicsPart : public graphics::IGraphicsDevice {
 public:
  // After the GT is up: the device's memory, context and kernels. False: nothing of it is left and every call fails.
  [[nodiscard]] virtual bool initialize() = 0;
  // Before the GT stops: everything given back while the GT is still there. Safe to call more than once.
  virtual void shutdown() = 0;
  // 15.3: before the GT's suspend (a submission in progress ends first, new ones are refused) and after its resume.
  virtual void suspend() = 0;
  virtual void resume() = 0;
  [[nodiscard]] virtual bool ready() const = 0;
  // Where present() shows images: `source(context)` is asked at each present() (null: no display now).
  using DisplaySource = IGraphicsProcessingUnit* (*)(void* context);
  virtual void set_display_source(DisplaySource source, void* context) = 0;

 protected:
  constexpr IIntelGen8GraphicsPart() = default;
  ~IIntelGen8GraphicsPart() = default;
};

// Made after the GT is up, on the GT it serves; initialize() is called by the instance. Null when memory runs out.
using Gen8GraphicsFactory = UniquePointer<IIntelGen8GraphicsPart> (*)(allocators::IAllocator& allocator, IntelGen8Gt& gt);

}  // namespace hardware::intel_gen8
