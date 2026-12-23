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

// The four firmware loaders of docs/Hardware/AMD/EvergreenNorthernIslands.md section 8: the CP microcode (8.2), the RLC (8.3), the MC
// sequencer (8.4) and the SMC of the discrete chips with its mailbox (8.5). Every loader takes the images from AmdEvergreenFirmware,
// which has checked their sizes.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWindows.hpp"

namespace hardware::amd_evergreen {

// 8.2. False (nothing written) when the PFP or ME image is not loaded or not of the chip's size.
[[nodiscard]] bool load_cp_microcode(AmdEvergreenHardware& hw, const AmdEvergreenFirmware& firmware);

// 8.3: the GPU addresses of the IGP buffers (AmdEvergreenRlc builds them); ignored on discrete chips.
struct RlcBufferAddresses {
  uint64_t save_restore = 0;
  uint64_t clear_state = 0;
};
// 8.3 load and start. False (nothing written) when the RLC image is missing or of the wrong size, or when an IGP is given no buffers.
[[nodiscard]] bool load_rlc(AmdEvergreenHardware& hw, const AmdEvergreenFirmware& firmware, const RlcBufferAddresses* igp_buffers);
// RLC_CNTL = 0 (IH suspend, 8.3).
void stop_rlc(AmdEvergreenHardware& hw);

// 8.4.
enum class McFirmwareResult : uint8_t {
  Loaded,           // programmed and started; `training_complete` says whether MEM_FALL_OUT_CMD came within usec_timeout
  NotGddr5,         // not needed: the memory is not GDDR5
  AlreadyRunning,   // not needed: the sequencer runs (the VBIOS started it)
  NotApplicable,    // the chip has no MC firmware (not BTC or Cayman)
  NoImage,          // the chip needs it but the image is not loaded
};
struct McFirmwareOutcome {
  McFirmwareResult result = McFirmwareResult::NotApplicable;
  bool training_complete = false;
};
McFirmwareOutcome load_mc_firmware(AmdEvergreenHardware& hw, const AmdEvergreenFirmware& firmware);
// The chip's 29-pair MC I/O debug table (GoldenRegisters companion section 2); empty for chips without MC firmware.
ArrayView<const tables::IoDebugEntry> mc_io_debug_table(const AmdEvergreenChip& chip);

// 8.5: the SMC of a discrete chip.
struct SmcResponse {
  bool sent = false;      // false: the SMC is not running, nothing was written
  uint8_t value = 0;      // HOST_SMC_RESP; 0 after a time-out
  bool ok() const { return sent && value == 0x01; }
};
class AmdEvergreenSmc {
 public:
  // Header offsets of the table locations (8.5).
  static constexpr uint32_t kSoftRegisters = 0x08, kStateTable = 0x0C, kFanTable = 0x10, kCacTable = 0x14, kMcRegisterTable = 0x20,
                            kMcArbDramAutoRefreshTable = 0x2C, kSpllTable = 0x30;

  AmdEvergreenSmc(AmdEvergreenHardware& hw, AmdEvergreenSmcSram& sram) : hw_(hw), sram_(sram) {}
  // Steps 1-4. False (the SMC stays in reset) when the chip has no SMC, the image is not loaded or does not fit the SRAM.
  [[nodiscard]] bool upload(const AmdEvergreenFirmware& firmware);
  // Step 5: clock on, then reset released.
  void start();
  // Back into reset with the clock stopped (step 1 alone; DPM disable).
  void halt();
  bool running();
  [[nodiscard]] SmcResponse send(uint8_t message);
  // Waits for SMC_IO.SMC_STOP_MODE; false on a time-out.
  [[nodiscard]] bool wait_for_inactive();
  // The 16-bit SRAM address that the firmware header holds at `header_offset`; false when SRAM cannot be read there or the table is
  // one the chip's header does not have (fan, CAC, arbiter, SPLL are Cayman only).
  [[nodiscard]] bool table_address(uint32_t header_offset, uint16_t* address);

 private:
  AmdEvergreenHardware& hw_;
  AmdEvergreenSmcSram& sram_;
};

}  // namespace hardware::amd_evergreen
