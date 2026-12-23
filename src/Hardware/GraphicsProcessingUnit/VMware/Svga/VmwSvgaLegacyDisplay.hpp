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
// The legacy display unit of a VMware SVGA device (Svga.md 12.2): one framebuffer in VRAM that the device shows from SVGA_REG_FB_OFFSET.
//
// set_mode() is the mode set of 12.2 for a framebuffer of fb_width x fb_height pixels, `pitch` bytes per line, and the active display units:
//   1. the pitch: SVGA_REG_PITCHLOCK with SVGA_CAP_PITCHLOCK, else FIFO SVGA_FIFO_PITCHLOCK with SVGA_FIFO_CAP_PITCHLOCK, else none (QEMU: the device
//      chooses, and the pitch is read from SVGA_REG_BYTES_PER_LINE afterwards);
//   2. without SVGA_CAP_DISPLAY_TOPOLOGY WIDTH/HEIGHT are the bounding box of the active displays (and nothing is written when none is active); with it
//      the framebuffer's size, then NUM_GUEST_DISPLAYS (the active count, 1 if none) and DISPLAY_ID, IS_PRIMARY, POSITION_X/Y, WIDTH/HEIGHT of each
//      active unit under one hold of the register lock (the device reads them as a group);
//   3. BITS_PER_PIXEL = 32 only with SVGA_CAP_8BIT_EMULATION; DEPTH must read 24 (32 bpp) or the mode is refused;
//   4. FB_OFFSET and BYTES_PER_LINE are read back, and with them the colour masks: the unit draws 32-bit pixels only, so it refuses a device that
//      reports another bits-per-pixel or masks other than x8r8g8b8 / x8b8g8r8 (the unit's decision; 12.2 names only the DEPTH check).
// The framebuffer must lie inside VRAM: offset + pitch * height <= VRAM, and pitch * height < VRAM as Linux checks.
//
// update() reports a changed rectangle with SVGA_CMD_UPDATE, clipped to the framebuffer, unless SVGA_REG_TRACES = 1 (the device then sees the writes
// itself and nothing has to be sent). Thread-safe (one lock; lock order: this lock, the register file's, the sink's).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFences.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaModes.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

enum class LegacyStatus : uint8_t {
  Ok,
  BadLayout,      // a display outside the framebuffer, a negative position, a unit the device does not have, a pitch below width * 4
  DepthRefused,   // SVGA_REG_DEPTH is not 24 after the mode set, or BITS_PER_PIXEL is not 32
  BadFormat,      // colour masks other than x8r8g8b8 / x8b8g8r8
  OutsideVram,    // the framebuffer does not fit VRAM at FB_OFFSET
  NoCommandPath,  // update() without SVGA_REG_TRACES and without a sink
  SinkFailed,
};
const char* legacy_status_name(LegacyStatus status);

struct LegacyFramebuffer {
  uint32_t offset = 0;      // SVGA_REG_FB_OFFSET: where in VRAM the guest draws
  uint32_t pitch = 0;       // bytes per line the device uses
  uint32_t width = 0, height = 0;
  bool bgr = true;          // memory order B, G, R, x (red mask 0xFF0000)
  bool written = false;     // false: no display was active without topology, nothing was written
};

class VmwSvgaLegacyDisplay {
 public:
  // `fifo`: the SVGA II FIFO (FIFO pitch lock), or null. `sink`: where UPDATE goes (null: only with TRACES). `traces`: what enable_device() wrote.
  VmwSvgaLegacyDisplay(VmwSvgaRegisterFile& registers, VmwSvgaFifo* fifo, IVmwSvgaCommandSink* sink, const VmwSvgaDeviceInfo& info, uint32_t traces)
      : registers_(registers), fifo_(fifo), sink_(sink), info_(info), traces_(traces != 0) {}
  VmwSvgaLegacyDisplay(const VmwSvgaLegacyDisplay&) = delete;
  VmwSvgaLegacyDisplay& operator=(const VmwSvgaLegacyDisplay&) = delete;

  // `displays` is indexed by unit (at most the unit count). `pitch` is used where the device lets the guest fix it.
  [[nodiscard]] LegacyStatus set_mode(uint32_t fb_width, uint32_t fb_height, uint32_t pitch, ArrayView<const VmwSvgaScreen> displays,
                                      LegacyFramebuffer* out);
  // A changed rectangle (clipped to the framebuffer; an empty one sends nothing).
  [[nodiscard]] LegacyStatus update(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  // How the pitch was fixed by the last set_mode(): 0 none (read from the device), 1 the register, 2 the FIFO.
  uint32_t pitch_lock_used() const { return pitch_lock_used_; }
  const LegacyFramebuffer& current() const { return current_; }
  bool traces() const { return traces_; }

 private:
  VmwSvgaRegisterFile& registers_;
  VmwSvgaFifo* fifo_;
  IVmwSvgaCommandSink* sink_;
  const VmwSvgaDeviceInfo& info_;
  bool traces_;
  kernel::Mutex mutex_;
  LegacyFramebuffer current_;
  uint32_t pitch_lock_used_ = 0;
};

}  // namespace hardware::vmw_svga
