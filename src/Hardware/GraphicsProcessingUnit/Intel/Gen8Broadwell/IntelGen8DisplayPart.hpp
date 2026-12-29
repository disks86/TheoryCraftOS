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

// What the Gen8 driver instance needs of its display (docs/Hardware/Intel/Gen8Broadwell.md 7 step 3, 12, 14.4, 15.3): the interface
// between IntelGen8Instance and IntelGen8Display, so that the instance's order (the firmware framebuffer's GGTT range before the GT's
// step 3, the master register handed to the display after the GT is up and back to the GT when the display stops, suspend before the
// GT's and resume after it) is tested without the whole display engine, and so that the parts of the unit that never show a picture
// do not link it. The registration passes gen8_make_display (IntelGen8Display.hpp) as the instance's factory.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/IGraphicsProcessingUnit.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_gen8 {

class IntelGen8Gt;

// A primary plane the firmware left lit (7 step 3): the GGTT range its scan-out covers, page aligned. Empty: nothing lit.
struct Gen8FirmwareScanout {
  bool found = false;
  uint64_t ggtt = 0, bytes = 0;
  uint32_t planes = 0;   // bit n: pipe n's plane was lit
};

class IIntelGen8DisplayPart {
 public:
  virtual ~IIntelGen8DisplayPart() = default;

  // Before the GT's bring-up: the range of the GGTT the firmware's planes scan out of (kept off the scratch page, 7 step 3).
  virtual Gen8FirmwareScanout firmware_scanout() = 0;
  // After the GT's bring-up (the GT runs with a display-owned master register, Gen8GtOptions::standalone_interrupts false): the
  // display's bring-up, then its interrupts installed with the GT's half (IGtInterrupts) called from its handler. False: nothing of
  // the display is left and the GT owns the master register again.
  [[nodiscard]] virtual bool start(IntelGen8Gt& gt) = 0;
  // The display shut down and the master register given back to the GT. Safe to call when not running.
  virtual void stop() = 0;
  [[nodiscard]] virtual bool running() const = 0;
  // 15.3 (DisplayLegacy 15.7): suspend before the GT's own, resume after it. On failure the display is stopped by the caller.
  [[nodiscard]] virtual bool suspend() = 0;
  [[nodiscard]] virtual bool resume() = 0;
  // The fast routine of 14.4 (registers and atomics only): the display's handler, which calls the GT's half. True if it was ours.
  [[nodiscard]] virtual bool handle_interrupt() = 0;
  // The thread half: true once after handle_interrupt() saw a display event; service() re-detects the connectors.
  [[nodiscard]] virtual bool take_service_request() = 0;
  virtual bool service() = 0;
  // The object offered upward (null unless running).
  virtual IGraphicsProcessingUnit* device() = 0;
  virtual const char* error() const = 0;
};

// What the instance knows when it makes the display part.
struct Gen8DisplayContext {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* registers = nullptr;   // BAR 0's register half (the display registers are in it)
  driver::ITimeSource* time = nullptr;
  const IPciBus* pci = nullptr;                  // the ISA bridge (the PCH) and the display function's straps
  PciAddress device{0, 2, 0};
  uint16_t device_id = 0;
  IRegisterMapper* mapper = nullptr;             // combine_writes() for the scan-out's CPU view (null: write-back)
  bool vtd = false;                              // an IOMMU translates display reads
};

using Gen8DisplayFactory = UniquePointer<IIntelGen8DisplayPart> (*)(const Gen8DisplayContext& context);

}  // namespace hardware::intel_gen8
