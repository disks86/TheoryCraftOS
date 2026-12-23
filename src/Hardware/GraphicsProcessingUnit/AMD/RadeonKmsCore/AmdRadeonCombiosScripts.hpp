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

// The byte-code scripts of a COMBIOS video BIOS (docs/Hardware/AMD/RadeonKmsCore.Combios.md sections 4.3, 6 and 8): the MMIO, PLL and
// RAM-reset scripts that bring up an unposted board, their order, the video memory size, and the external TMDS transmitter's
// initialisation (the BIOS script, or the built-in SiI 164 sequence of LegacyDisplay section 8.2).
//
// The scripts come from an untrusted image: every read is bounds-checked, a script that runs off the image stops with Truncated, and a
// command the companion does not define stops it with Malformed (registers already written stay written: a script is not
// transactional on the hardware either). Waits are bounded as the companion says, run through the access's ITimeSource, and a wait
// that ran out is counted (wait_timeouts()) but does not stop the script, as the companion says for the MMIO and PLL waits.
//
// I2C writes (external TMDS) go through IAmdRadeonCombiosI2c, which the display code implements with its I2C engines (bit-banged on
// the GPIO buses, the I2C_CNTL engine for the MM bus).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"

namespace hardware::amd_radeon {

class IAmdRadeonCombiosI2c {
 public:
  // One register write to the 7-bit address `slave` on `bus`; false when the transfer failed (no acknowledge, bus error).
  [[nodiscard]] virtual bool write_register(const CombiosI2cBus& bus, uint8_t slave, uint8_t reg, uint8_t value) = 0;

 protected:
  IAmdRadeonCombiosI2c() = default;
  ~IAmdRadeonCombiosI2c() = default;
};

enum class ScriptStatus : uint8_t {
  Ok,
  Absent,      // the script's table is not in the ROM (nothing done)
  Truncated,   // the script runs past the end of the image (stopped there)
  Malformed,   // a command or operand the companion does not define (stopped there)
  I2cFailed,   // an I2C write failed (stopped there)
  NoI2c,       // the script writes to I2C but no I2C path or transmitter was given
};
const char* script_status_name(ScriptStatus status);

class AmdRadeonCombiosScripts {
 public:
  static constexpr uint32_t kMmioWaitPll = 8, kMmioWaitMc = 9;   // 8.1 wait selectors
  static constexpr uint32_t kPllPolls = 1000;                    // 8.2
  static constexpr uint32_t kRamPowerUpPolls = 20000;            // 8.3
  static constexpr uint32_t kProbePattern = 0xdeadbeef;          // 4.3
  static constexpr uint32_t kFrameBufferIndex = 0x80000000;      // MM_INDEX bit 31: the index addresses video memory

  // `i2c` may be null: scripts that write to I2C then stop with NoI2c.
  AmdRadeonCombiosScripts(const AmdRadeonCombios& rom, AmdRadeonRegisterAccess& access, IAmdRadeonCombiosI2c* i2c)
      : rom_(rom), access_(access), i2c_(i2c) {}

  // 8.1 to 8.3: one script at an image offset (0: Absent).
  [[nodiscard]] ScriptStatus run_mmio(uint32_t offset);
  [[nodiscard]] ScriptStatus run_pll(uint32_t offset);
  [[nodiscard]] ScriptStatus run_ram_reset(uint32_t offset);

  // 4.3: the video memory size, written to CONFIG_MEMSIZE (bytes). False on IGP chips (skipped) and when no table gives a size (nothing
  // written). `bytes` receives the size written.
  [[nodiscard]] bool memory_size(uint32_t* bytes);

  // 8.4: the board initialisation in its order. `resume` skips DYN_CLK_1 on the laptops where it hangs. Stops at the first script that
  // fails (Absent scripts are skipped). `memory_bytes`, if given, receives the size written by step 2 (0 when none).
  [[nodiscard]] ScriptStatus board_init(bool resume, uint32_t* memory_bytes = nullptr);
  static bool dyn_clk_hangs_on_resume(const AmdRadeonChip& chip);

  // Section 6 and LegacyDisplay 8.2: the external TMDS transmitter's set-up: the BIOS script when there is one (IGP: TMDS_POWER_ON with
  // a revision above 1; others: the EXT_TMDS_INFO script), else the built-in SiI 164 sequence at the transmitter's address.
  [[nodiscard]] ScriptStatus external_tmds_init(const ExternalTmds& tmds);

  uint32_t wait_timeouts() const { return wait_timeouts_; }

 private:
  ScriptStatus run_igp_tmds(uint32_t offset, const ExternalTmds& tmds);
  ScriptStatus run_ext_tmds(uint32_t offset, const ExternalTmds& tmds);
  ScriptStatus i2c_write(const ExternalTmds& tmds, uint8_t slave, uint8_t reg, uint8_t value);
  bool probe_memory(uint32_t mib);

  const AmdRadeonCombios& rom_;
  AmdRadeonRegisterAccess& access_;
  IAmdRadeonCombiosI2c* i2c_;
  uint32_t wait_timeouts_ = 0;
};

}  // namespace hardware::amd_radeon
