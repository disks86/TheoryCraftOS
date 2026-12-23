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

// Access to the registers of one HDMI controller through the placement table (docs/Hardware/Broadcom/Vc4Display.md section 5 "HDMI" and the placement
// table of Vc4Display.Registers.md): a register is named once (HdmiRegister) and found in the block and at the offset of the controller's variant
// (BCM2835, BCM2711 HDMI0/1, BCM2712 HDMI0/1). The blocks are the device tree's register ranges (`hdmi`, `hd`, `cec`, `csc`, `dvp`, `phy`, `packet`,
// `rm`); the `hd` block of BCM2711/2712 is shared by both controllers, so two HdmiRegs may hold the same space.
//
// Not synchronized (the display device serializes the encoders: the shared `hd` block holds both controllers' HDMI_VID_CTL and MAI registers).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::vc4_display {

using reg::HdmiBlock;
using reg::HdmiRegister;
using reg::HdmiVariant;

// The variant of HDMI port `port` on a chip; empty for a port the chip does not have (and for Cygnus).
[[nodiscard]] Optional<HdmiVariant> hdmi_variant(Chip chip, uint8_t port);
// The device tree `reg-names` entry of a block ("hdmi", "hd", "cec", "csc", "dvp", "phy", "packet", "rm"). On BCM2835 the two ranges are also known by
// position: `hdmi` is the first and `hd` the second (section 12.9, DMA).
StringView hdmi_block_name(HdmiBlock block);
// Whether the variant has a register at all.
bool hdmi_has(HdmiVariant variant, HdmiRegister r);
// The blocks a variant uses (bit n = HdmiBlock n).
uint32_t hdmi_blocks_used(HdmiVariant variant);

class HdmiRegs {
 public:
  explicit HdmiRegs(HdmiVariant variant) : variant_(variant) {}

  HdmiVariant variant() const { return variant_; }
  // Lends the space of one block (kept by reference until the HdmiRegs goes).
  void attach(HdmiBlock block, driver::IRegisterSpace& space);
  // True when every block the variant uses is attached and every register of the variant lies inside its block's window.
  [[nodiscard]] bool complete() const;

  bool has(HdmiRegister r) const { return hdmi_has(variant_, r); }
  // An access to a register the variant does not have (or whose block is missing) does nothing, reads 0 and is counted: the callers test has() first
  // for every register that is not common to all variants, so a non-zero count is a defect that the tests catch.
  uint32_t read(HdmiRegister r);
  void write(HdmiRegister r, uint32_t value);
  uint32_t update(HdmiRegister r, uint32_t mask, uint32_t value);
  void set_bits(HdmiRegister r, uint32_t bits) { (void)update(r, bits, bits); }
  void clear_bits(HdmiRegister r, uint32_t bits) { (void)update(r, bits, 0); }
  // Polls (mask & value) == expected through `time` (section 3.1 poll32 semantics).
  [[nodiscard]] bool poll(HdmiRegister r, uint32_t mask, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us, uint64_t interval_us);
  // A word `byte_offset` bytes past a register (the packet RAM slots after HDMI_RAM_PACKET_START); false if it leaves the block.
  [[nodiscard]] bool write_after(HdmiRegister r, uint32_t byte_offset, uint32_t value);
  // The block-relative byte offset of a register (the MAI data FIFO address for the audio DMA); empty when absent.
  Optional<uint32_t> offset_of(HdmiRegister r) const;
  uint32_t bad_accesses() const { return bad_accesses_; }

 private:
  driver::IRegisterSpace* space_for(HdmiRegister r, uint32_t* offset);

  HdmiVariant variant_;
  driver::IRegisterSpace* blocks_[reg::kHdmiBlockCount] = {};
  uint32_t bad_accesses_ = 0;
};

}  // namespace hardware::vc4_display
