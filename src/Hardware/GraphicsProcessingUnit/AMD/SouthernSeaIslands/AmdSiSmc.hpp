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

// The SMC of the GFX6 / GFX7 chips (docs/Hardware/AMD/SouthernSeaIslands.md sections 6.4, 8.4 and 15.5):
//   - the firmware load and start of GFX6 (radeon si_smc) and GFX7 discrete parts (ci_smc), into SMC RAM through the SMC index/data pair with
//     auto-increment, words most significant byte first;
//   - "running" as each generation defines it, and the GFX6 wait for idle;
//   - big-endian SMC RAM access for the driver tables, a partial last word merged with what is there;
//   - the message mailbox (8-bit results on GFX6, 16-bit SMU7 results on GFX7 and the APUs' SMU), with the GFX7 argument register;
//   - the temperature readings.
// The APUs (Kaveri, Kabini, Mullins) have no SMC image: their SMU always runs, and its RAM (the DPM tables of Dpm.md section 6) is reachable
// from the start up to the end SouthernSeaIslands.Dpm.md 6.1 gives (0x40000), with the SMU7_Firmware_Header at 0x20000 as on the discrete parts.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

enum class SmcStatus : uint8_t {
  Ok,
  NoMore,                // GFX7 result 2
  NotNow,                // GFX7 result 3
  UnknownVoltageTable,   // GFX7 result 0xFD
  UnknownCommand,        // GFX7 result 0xFE
  Failed,                // 0xFF
  UnknownResult,         // any other non-zero result
  Timeout,               // SMC_RESP_0 stayed 0 for the register time-out
  NotRunning,            // 6.4: not sent
  NotPresent,            // no SMC image (load), or an APU (load / start)
  BadImage,              // a size that is not a multiple of 4, or an image that does not fit SMC RAM
  BadAddress,            // an SMC RAM access that is not word aligned or not below the RAM limit
  BootTimeout,           // GFX7: RCU_UC_EVENTS.BOOT_SEQ_DONE never came
  StartTimeout,          // GFX7: the program counter never reached the firmware
};
const char* smc_status_name(SmcStatus status);
// 6.4: a result register value to a status (GFX6 knows only 1 and 0xFF).
[[nodiscard]] SmcStatus smc_result(Generation generation, uint32_t response);

// 8.4: where the GFX6 firmware header (at SMC address 0x10000) keeps the addresses of the driver tables.
enum class SmcHeaderField : uint8_t {
  SoftRegisters = 0x0C,
  StateTable = 0x10,
  FanTable = 0x14,
  CacConfig = 0x18,
  McRegisterTable = 0x24,
  ArbiterTable = 0x30,
  SpllTable = 0x38,
  DteConfig = 0x40,
  PapmParameters = 0x48,
};
// Smc companion section 3: the fields of SMU7_Firmware_Header (256 bytes) at SMC address 0x20000 on the GFX7 discrete parts.
enum class Smu7HeaderField : uint8_t {
  Version = 0x14,
  HeaderSize = 0x18,
  Flags = 0x1C,
  EntryPoint = 0x20,
  CodeSize = 0x24,
  ImageSize = 0x28,
  Rtos = 0x2C,
  SoftRegisters = 0x30,
  DpmTable = 0x34,
  FanTable = 0x38,
  CacConfigTable = 0x3C,
  CacStatusTable = 0x40,
  McRegisterTable = 0x44,
  McArbDramTimingTable = 0x48,
  PmFuseTable = 0x4C,
  Globals = 0x50,
  Signature = 0xFC,
};
inline constexpr uint32_t kSmu7HeaderBytes = 256;
inline constexpr uint32_t kSmcHeaderGfx6 = 0x10000;
inline constexpr uint32_t kSmcHeaderGfx7 = 0x20000;
// Dpm.md 6.1: the end of the APUs' SMU RAM.
inline constexpr uint32_t kSmcRamEndApu = 0x40000;
// 8.4 GFX7: "running" needs SMC_PC_C at or above this.
inline constexpr uint32_t kSmcFirmwareEntryGfx7 = 0x20100;
// 8.4: the jump to the entry point written to SMC address 0, as a word assembled most significant byte first.
inline constexpr uint32_t kSmcJumpGfx6 = 0x0E004040;
inline constexpr uint32_t kSmcJumpGfx7 = 0xE0008040;

class AmdSiSmc {
 public:
  AmdSiSmc(AmdSiRegisterAccess& access, Chip chip);
  AmdSiSmc(const AmdSiSmc&) = delete;
  AmdSiSmc& operator=(const AmdSiSmc&) = delete;

  bool apu() const { return apu_; }

  // 8.4: holds the SMC in reset with its clock stopped (GFX6: reset, then clock; GFX7: wait for the boot sequence, MISC_CNTL = 1, clock, reset).
  [[nodiscard]] SmcStatus stop();
  // 8.4: stop(), then the image into SMC RAM at its start address. The SMC stays stopped; the driver tables go in before start().
  [[nodiscard]] SmcStatus load(const AmdSiFirmwareImage& image);
  // 8.4: the jump at address 0, clock on, reset released. GFX7 then waits (register time-out) for the program counter to reach the firmware.
  [[nodiscard]] SmcStatus start();
  // 8.4 "running": GFX6 RST_REG and CK_DISABLE clear; GFX7 CK_DISABLE clear and SMC_PC_C >= 0x20100. APUs always.
  [[nodiscard]] bool running();
  // 8.4 GFX6: waits for SMC_SYSCON_CLOCK_CNTL_0.CKEN (bit 24) to clear.
  [[nodiscard]] bool wait_idle();

  // SMC RAM: [address, address + bytes) written big-endian, a partial last word merged with what is there. Fails (nothing written) unless the
  // address is a multiple of 4 and the range lies below ram_limit(). ram_limit() is the end of the loaded image (0 before load()); on the APUs
  // it is kSmcRamEndApu from the start.
  [[nodiscard]] SmcStatus write_ram(uint32_t address, ConstByteView bytes);
  // The same at any byte address (a single byte or 16-bit field of a table): the words the range touches are read, the bytes replaced in
  // big-endian order, and written back. BadAddress (nothing written) when the range leaves ram_limit(). An empty range writes nothing.
  [[nodiscard]] SmcStatus write_ram_bytes(uint32_t address, ConstByteView bytes);
  [[nodiscard]] SmcStatus read_ram_word(uint32_t address, uint32_t* value);
  [[nodiscard]] SmcStatus write_ram_word(uint32_t address, uint32_t value);
  uint32_t ram_limit() const { return ram_limit_; }
  // 8.4 GFX6: the table address the firmware header gives for `field`. BadAddress on GFX7 (whose header has another layout).
  [[nodiscard]] SmcStatus header_address(SmcHeaderField field, uint32_t* address);
  // 8.4 GFX7: a word of the SMU7_Firmware_Header at 0x20000. BadAddress on GFX6 and when the loaded image does not hold the whole 256-byte
  // header. On the APUs the header is the system firmware's, read from their SMU RAM (Dpm.md 6.2 step 1).
  [[nodiscard]] SmcStatus smu7_header_word(Smu7HeaderField field, uint32_t* value);

  // 6.4: sends `message` and waits for the result. `argument`, when given, goes first to SMC_MSG_ARG_0 (GFX7 and the APUs) or SMC_SCRATCH0
  // (GFX6, PPSMC_MSG_SetEnabledLevels / SetForcedLevels).
  [[nodiscard]] SmcStatus send(uint32_t message);
  [[nodiscard]] SmcStatus send(uint32_t message, uint32_t argument);
  // The reply parameter: SMC_MSG_ARG_0 on GFX7 discrete parts, SMC_SYSCON_MSG_ARG_0 (SMC space) on the APUs. 0 on GFX6 (no such register).
  uint32_t reply_argument();

  // 15.5: the temperature in thousandths of a degree.
  int32_t temperature_millicelsius();
  // 15.5: the clock the timers see, from the reference clock of the VBIOS firmware-information table (AtomBios), reading the selection
  // registers (CG_CLKPIN_CNTL / _2 on GFX6, in the SMC space on GFX7; GENERAL_PWRMGT on the APUs). 0 for a reference of 0.
  uint32_t timer_reference_khz(uint32_t reference_khz);

 private:
  [[nodiscard]] SmcStatus send_locked(uint32_t message, bool with_argument, uint32_t argument);
  uint32_t message_register() const;
  uint32_t response_register() const;

  AmdSiRegisterAccess& access_;
  Generation generation_;
  bool apu_;
  uint32_t ram_limit_ = 0;
  kernel::Mutex mailbox_mutex_;   // one message at a time: message, poll, result (and the argument)
};

// 15.5 decoders, without the registers.
int32_t decode_thermal_status(uint32_t cg_mult_thermal_status);   // degrees C
int32_t decode_apu_temperature(uint32_t value);                   // degrees C
// 15.5 rule for the timer clock. GFX6: 10 MHz with MUX_TCLK_TO_XCLK (CG_CLKPIN_CNTL_2 bit 8), else reference / 4 with XTALIN_DIVIDE
// (CG_CLKPIN_CNTL bit 1), else the reference. GFX7 APUs: reference / 2 with GPU_COUNTER_CLK (GENERAL_PWRMGT bit 15). GFX7 discrete: reference / 4
// with XTALIN_DIVIDE, else the reference. Registers a rule does not use are ignored.
uint32_t timer_reference_khz(Generation generation, bool apu, uint32_t reference_khz, uint32_t cg_clkpin_cntl, uint32_t cg_clkpin_cntl_2,
                             uint32_t general_pwrmgt);
inline constexpr uint32_t kTclkKhz = 10000;

}  // namespace hardware::amd_si
