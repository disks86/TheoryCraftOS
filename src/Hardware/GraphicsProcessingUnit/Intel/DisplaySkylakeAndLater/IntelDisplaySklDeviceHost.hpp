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


// What a display device of this unit needs from the Intel family unit that owns the PCI function (docs/Hardware/DriverArchitecture.md
// 4.2; DisplaySkylakeAndLater.md 4, 9.1, 9.3, 12.16.3, 14.1). The family unit maps BAR 0, owns the GGTT and stolen memory, and owns the
// interrupt line that the GT and the display share; it hands the display device these through IIntelDisplaySklHost.
//
//   scanout()            the framebuffer the device shows: a CPU view (write-combined or uncached, 9.1: the display does not snoop) and
//                        the GGTT address the planes fetch it from (9.1 alignment: 256 KiB on versions 9-11, 4 KiB from 12). The
//                        framebuffer is linear XRGB8888, which never goes through a display page table (9.3: only tiled surfaces do),
//                        so the device needs no DPT pages.
//   fbc_stolen_memory()  stolen memory for the compressed framebuffer of 12.16.3 (null: no FBC)
//   gt_interrupts()      the GT's side of the shared top-level interrupt register (14.1), called from the display's fast routine
//   attach_interrupt()   the display's fast routine on the shared line; false: no line (the device polls its interrupt tree)
//   request_service()    the fast routine found work: run IntelDisplaySklDisplayDevice::service() in thread context soon
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCrc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklFbc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOpRegion.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_skl {

struct IntelDisplaySklScanout {
  ByteView cpu;          // the whole buffer, CPU side
  uint64_t ggtt = 0;     // its GGTT address
};

// The display's fast routine as the family unit's interrupt handler calls it: true when the interrupt was the display's (or the GT's,
// which the routine hands to gt_interrupts()).
class IIntelDisplaySklInterruptRoutine {
 public:
  [[nodiscard]] virtual bool display_interrupt() = 0;

 protected:
  IIntelDisplaySklInterruptRoutine() = default;
  ~IIntelDisplaySklInterruptRoutine() = default;
};

class IIntelDisplaySklHost {
 public:
  [[nodiscard]] virtual bool scanout(IntelDisplaySklScanout* out) = 0;
  virtual IFbcStolenMemory* fbc_stolen_memory() = 0;
  virtual IGtInterrupts* gt_interrupts() = 0;
  [[nodiscard]] virtual bool attach_interrupt(IIntelDisplaySklInterruptRoutine& routine) = 0;
  virtual void detach_interrupt() = 0;
  virtual void request_service() = 0;

 protected:
  IIntelDisplaySklHost() = default;
  ~IIntelDisplaySklHost() = default;
};

// The board side of a MIPI DSI panel's VBT sequences (8.6.7 block 53) that the display engine does not reach: a SoC GPIO through the
// platform's GPIO controller (every GPIO element on Broxton/Gemini Lake; on version 11+ a GPIO number the display does not drive
// natively, numbers 10 and up), one write on a board I2C controller (the VBT's bus number is an ACPI-described controller, not GMBUS),
// and a PMIC register read-modify-write. The Intel family unit implements it with the platform's GPIO, I2C and PMIC drivers. Each
// returns false when the request could not be carried out; the panel sequence then fails and the panel is not lit.
class IIntelDisplaySklPanelBus {
 public:
  [[nodiscard]] virtual bool gpio(uint8_t index, uint8_t number, bool level) = 0;
  [[nodiscard]] virtual bool i2c_write(uint8_t bus, uint16_t address, uint8_t reg, ConstByteView payload) = 0;
  [[nodiscard]] virtual bool pmic_update(uint16_t address, uint32_t reg, uint32_t value, uint32_t mask) = 0;

 protected:
  IIntelDisplaySklPanelBus() = default;
  ~IIntelDisplaySklPanelBus() = default;
};

// Everything a display device is built from. The pointers must outlive the device; the views are copied by the parts that keep them
// (the VBT and the DMC image are copied at start()).
struct IntelDisplaySklDeviceConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* registers = nullptr;   // BAR 0 (the display's MMIO, 5.1)
  driver::ITimeSource* time = nullptr;
  DisplayInfo info;                              // identify() of 1.2-1.4
  PchType pch = PchType::None;                   // detect_pch() of 1.5
  IIntelDisplaySklHost* host = nullptr;
  ConstByteView vbt;                             // the VBT found by 8.6.1 (empty: the defaults of 8.6.6)
  ConstByteView dmc;                             // the DMC firmware file of 8.2 (empty: none; the display runs without DC states)
  IntelDisplaySklOpRegion* opregion = nullptr;   // the ACPI OpRegion of 8.6.5 (null: none, as on discrete parts)
  VgaAccess vga;                                 // for the legacy VGA plane (12.16.9)
  bool s0ix = false;                             // the platform suspends to idle (15.3)
  IIntelDisplaySklPanelBus* panel_bus = nullptr; // a DSI panel's board GPIO / I2C / PMIC elements (null: those elements fail)
  const char* name = "Intel display";
  // Receives, from the interrupts' thread half, every event the device itself does not act on: vblank, flip done, DSB done, pipe CRC
  // (IntelDisplaySklUserApi::on_crc_done), plane faults, pipe DMC, PSR, OpRegion requests, PM demand, register time-outs, DBUF
  // overlaps, and the underrun and hot-plug reports after the device's own handling. Null: they are dropped. Must outlive the device.
  IDisplayInterruptSink* events = nullptr;
};

}  // namespace hardware::intel_display_skl
