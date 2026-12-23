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

// The legacy VGA registers as the VBIOS handling reaches them through BAR0 (docs/Hardware/Nvidia/VideoBios.md section 5 "VGA CRTC
// registers used by the VBIOS", section 7; VideoBios.InitOpcodes.md "VGA port and indexed register access"): the port mapping of each
// generation, the indexed CRTC/sequencer/graphics registers, the extended-register lock, the VGA owner (with the NV11 rules), and the
// monochrome remap of the colour port numbers.
//
// The object is not synchronized: an index/data pair is two accesses, so its owner serializes every call.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware {
namespace nv_vbios {

// BAR0 bases of the VGA port blocks: PCIO (CRTC, attribute, input status) and PVIO (misc, sequencer, graphics), one per head 0x2000 apart.
inline constexpr uint32_t kVgaPcioBase = 0x601000, kVgaPvioBase = 0x0c0000, kVgaHeadStride = 0x2000;
inline constexpr uint16_t kVgaCrtcPort = 0x3d4, kVgaSequencerPort = 0x3c4, kVgaGraphicsPort = 0x3ce, kVgaMiscWrite = 0x3c2,
                          kVgaMiscRead = 0x3cc;
// CRTC registers the VBIOS handling uses.
inline constexpr uint8_t kCrLockPreNv50 = 0x1f, kCrLockNv50 = 0x3f, kCrOwner = 0x44, kCrNv11Tie = 0x2e, kCrNv11Sl = 0x28,
                         kCrNv11Tv = 0x33, kCrScratchIndex = 0x57, kCrScratchData = 0x58;
inline constexpr uint8_t kCrUnlockValue = 0x57, kCrLockValue = 0x99;
// VGA owner values (CR44): head A, head B, both heads tied (NV11).
inline constexpr uint8_t kVgaOwnerHeadA = 0, kVgaOwnerHeadB = 3, kVgaOwnerTied = 4;
inline constexpr uint32_t kNv11HeadTie = 0x001084;   // bit 28 set = the two heads are tied

class NvVbiosVga {
 public:
  NvVbiosVga(driver::IRegisterSpace& bar0, uint16_t chipset) : bar0_(bar0), chipset_(chipset) {}

  uint16_t chipset() const { return chipset_; }
  // BAR0 address of a VGA port for `head` (a negative head, a head-less boot script, uses head 0). False for a port the document does not
  // map before NV50 (only CRTC, attribute, input status, misc, sequencer and graphics ports are mapped there).
  [[nodiscard]] bool port_address(uint16_t port, int head, uint32_t* address) const;

  // Byte access to a port. False (and no access) for a port port_address() refuses.
  [[nodiscard]] bool read_port(uint16_t port, int head, uint8_t* value);
  [[nodiscard]] bool write_port(uint16_t port, int head, uint8_t value);
  // Indexed access: the index byte to `port`, the data byte at `port + 1`.
  [[nodiscard]] bool read_indexed(uint16_t port, uint8_t index, int head, uint8_t* value);
  [[nodiscard]] bool write_indexed(uint16_t port, uint8_t index, int head, uint8_t value);

  // CRTC register shorthands (port 0x3d4).
  uint8_t crtc(uint8_t index, int head = 0);
  void set_crtc(uint8_t index, uint8_t value, int head = 0);
  uint8_t sequencer(uint8_t index, int head = 0);
  void set_sequencer(uint8_t index, uint8_t value, int head = 0);

  // The colour port numbers (0x3d0 - 0x3df) moved to the monochrome ones (0x3b0 - 0x3bf) when the misc output register (read at 0x3cc)
  // has bit 0 clear; other ports unchanged (the devinit specification's rule).
  uint16_t remap_mono(uint16_t port, int head);

  // Extended CRTC registers: unlock writes 0x57, lock 0x99, to CR1F before NV50 (CR3F from NV50); on NV11 also CR1F of head 1 unless
  // 0x001084 bit 28 ties the heads.
  void set_extended_lock(bool locked);

  // The VGA owner (CR44 on head 0; NV11: the head-tie bit, then CR28 bit 7 and CR33 bit 0 of both heads).
  uint8_t owner();
  // Sets the owner (0, 3 or 4). NV11 reads CR1F of both heads first (a lock-up workaround) and writes CR2E twice after CR44.
  void set_owner(uint8_t owner);

  // Indexed scratch: CR57 = index, then CR58. The flat-panel strap of BMP < 5 boards is CR58 bits 3:0 with CR57 = 0x0f.
  uint8_t crtc_scratch(uint8_t index, int head = 0);

 private:
  driver::IRegisterSpace& bar0_;
  uint16_t chipset_;
};

}  // namespace nv_vbios
}  // namespace hardware
