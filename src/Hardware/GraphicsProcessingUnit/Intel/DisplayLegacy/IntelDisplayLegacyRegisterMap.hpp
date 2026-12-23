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

// Register addresses (docs/Hardware/Intel/DisplayLegacy.md section 4.1): turns a generated reg::Reg, an instance index and an element
// index into the MMIO offset for one platform. No other code adds a pipe, transcoder or platform displacement by hand.
//
// Instance index: for Pipe, Transcoder and Cursor registers the pipe or transcoder (0 A, 1 B, 2 C, 3 the Haswell/Broadwell eDP
// transcoder); for the others whatever the document indexes the register by (pipe, port, PLL, PPS instance, GPIO pin). An index the
// platform does not have is a programming error and stops the OS (as an out-of-bounds ArrayView access does), never a stray write.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

namespace hardware::intel_display_legacy {

enum Pipe : uint8_t { kPipeA = 0, kPipeB = 1, kPipeC = 2 };
enum Transcoder : uint8_t { kTranscoderA = 0, kTranscoderB = 1, kTranscoderC = 2, kTranscoderEdp = 3 };

class RegisterMap {
 public:
  RegisterMap() = default;
  explicit RegisterMap(const Chip& chip);

  // The display block base `DB` (0x180000 on Valleyview and Cherryview).
  uint32_t display_base() const { return display_base_; }
  uint32_t gmbus_base() const { return gmbus_base_; }
  uint32_t pps_base() const { return pps_base_; }
  // Number of pipes the block tables have (1 on i845G/i865G, 3 on Ivy Bridge, Haswell, Broadwell, Cherryview, 2 otherwise).
  uint8_t pipes() const { return pipes_; }
  bool has_edp_transcoder() const { return edp_transcoder_; }

  // Displacements of section 4.1 (address of the instance minus the address of instance A), including DB.
  [[nodiscard]] uint32_t pipe_offset(uint8_t pipe) const;
  [[nodiscard]] uint32_t transcoder_offset(uint8_t transcoder) const;
  [[nodiscard]] uint32_t cursor_offset(uint8_t pipe) const;

  // The MMIO offset of `reg` for instance `index` and array element `element`.
  [[nodiscard]] uint32_t address(const reg::Reg& reg, uint32_t index = 0, uint32_t element = 0) const;

 private:
  uint32_t display_base_ = 0;
  uint32_t gmbus_base_ = 0;
  uint32_t pps_base_ = 0x61200;
  uint32_t pipe_blocks_[4] = {0x70000, 0x71000, 0x72000, 0x7F000};
  uint32_t transcoder_blocks_[4] = {0x60000, 0x61000, 0x62000, 0x6F000};
  uint32_t cursor_blocks_[3] = {0x70080, 0x700C0, 0x72080};
  uint8_t pipes_ = 2;
  bool edp_transcoder_ = false;
};

// Section 6.1, PIPESTAT: enables in bits 31:16, write-one-to-clear status in 15:0. The value to write to change the enables and clear
// only `clear_status` (writing back a value just read would clear every pending status bit).
[[nodiscard]] constexpr uint32_t pipestat_write_value(uint32_t enables, uint32_t clear_status) {
  return (enables & 0xFFFF0000u) | (clear_status & 0x0000FFFFu);
}

// Section 6.1, PP_CONTROL: on every platform without DDI the write needs the unlock key 0xABCD in bits 31:16 (PANEL_UNLOCK_REGS);
// Haswell/Broadwell (LPT) have no lock field and get 0 there.
[[nodiscard]] constexpr uint32_t pp_control_write_value(bool ddi_platform, uint32_t value) {
  return (value & 0x0000FFFFu) | (ddi_platform ? 0u : 0xABCD0000u);
}

}  // namespace hardware::intel_display_legacy
