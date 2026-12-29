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

// The system management controller of the R7xx chips (docs/Hardware/AMD/R600R700.md section 8.4): its RAM through the
// SMC_SRAM_ADDR / SMC_SRAM_DATA pair (big-endian packing, the trailing partial word by read-modify-write), the reset and clock
// control in SMC_IO, the microcode load with the per-chip interrupt vectors, and the one-byte host messages.
//
// The address/data pair and the message register are shared by every caller (the DPM code, the UVD power messages, the thermal
// interrupt), so each RAM transfer and each message runs under the object's own lock. Nothing here sleeps under a spin lock: waits
// go through the Mmio's ITimeSource. R6xx chips have no SMC: every call refuses with NoSmc.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// 8.4 message codes (ppsmc.h).
enum class AmdR600SmcMessage : uint8_t {
  Halt = 0x10,
  Resume = 0x11,
  ZeroLevelsDisabled = 0x13,
  OneLevelsDisabled = 0x14,
  TwoLevelsDisabled = 0x15,
  EnableThermalInterrupt = 0x16,
  RunningOnAc = 0x17,
  SwitchToSwState = 0x20,
  SwitchToInitialState = 0x40,
  NoForcedLevel = 0x41,
  ForceHigh = 0x42,
  ForceMediumOrHigh = 0x43,
  SwitchToMinimumPower = 0x51,
  ResumeFromMinimumPower = 0x52,
  NoDisplay = 0x5D,
  HasDisplay = 0x5E,
  UvdPowerOff = 0x60,
  UvdPowerOn = 0x61,
};

enum class AmdR600SmcStatus : uint8_t {
  Ok,
  NoSmc,        // an R6xx chip
  BadAddress,   // not a multiple of 4, or the transfer reaches past the caller's limit or past 64 KiB
  BadImage,     // empty, or too large to fit between 0x0100 and the end of SMC RAM
  NotRunning,   // a message while the SMC is held in reset or its clock is off
  Failed,       // the SMC answered 0xFF
  BadResponse,  // the SMC answered something other than 0x01 or 0xFF
  Timeout,      // no answer within the timeout
};
const char* smc_status_name(AmdR600SmcStatus status);

// 8.4 the layout facts of SMC memory.
inline constexpr uint32_t kSmcRamBytes = 0x10000;
inline constexpr uint32_t kSmcUcodeStart = 0x0100;
inline constexpr uint32_t kSmcStateTable = 0xB000;
inline constexpr uint32_t kSmcSoftRegisters = 0x0104;
inline constexpr uint32_t kSmcVectorBytes = 64;      // the table covers 0xFFC0 to 0xFFFF
inline constexpr uint32_t kSmcVectorSkip = 0x18;     // the first 0x18 bytes are not written
// The message wait of 8.4 polls in 1 us steps; the bound is the driver's usual 100 ms (kDefaultTimeoutUs).

class AmdR600Smc {
 public:
  explicit AmdR600Smc(AmdR600Mmio& mmio) : mmio_(mmio) {}
  AmdR600Smc(const AmdR600Smc&) = delete;
  AmdR600Smc& operator=(const AmdR600Smc&) = delete;

  bool present() const { return mmio_.chip().r7xx(); }

  // The 64-byte vector table of 8.4 for this chip (16 groups of 4 bytes, SMC addresses 0xFFC0..0xFFFF). False on R6xx.
  [[nodiscard]] bool vector_table(ArrayView<uint8_t> out) const;

  // RAM. `address` a multiple of 4; every word written lies below `limit` (exclusive end of the region the caller owns) and
  // below 64 KiB. A trailing part of fewer than 4 bytes replaces the high-order bytes of its word (read-modify-write).
  [[nodiscard]] AmdR600SmcStatus write_ram(uint32_t address, ConstByteView bytes, uint32_t limit);
  [[nodiscard]] AmdR600SmcStatus read_ram(uint32_t address, ArrayView<uint8_t> out, uint32_t limit);
  [[nodiscard]] AmdR600SmcStatus clear_ram(uint32_t limit);   // zeroes [0, limit)

  // SMC_IO: stop = clock off and held in reset (load step 1); start = reset released and clock on (step 5).
  void stop();
  void start();
  bool running();

  // Load steps 1 to 4: stop, clear RAM up to the end of the image, copy `image` to 0x0100, program the interrupt vectors. The SMC is
  // left stopped: the caller uploads its tables, then calls start() (DPM enable, R600R700.Dpm.md 7.9 steps 14 to 17).
  [[nodiscard]] AmdR600SmcStatus load(ConstByteView image);
  // The exclusive end of the region a load of `image_bytes` clears and fills.
  static uint32_t load_limit(uint32_t image_bytes) { return kSmcUcodeStart + image_bytes; }

  // A message: the code into HOST_SMC_MSG, then HOST_SMC_RESP polled every 1 us until nonzero.
  [[nodiscard]] AmdR600SmcStatus send(AmdR600SmcMessage message, uint64_t timeout_us = kDefaultTimeoutUs);
  // R600R700.Dpm.md 7.10 step 3: after Halt, wait until the firmware is inactive, that is until SMC_IO.SMC_STOP_MODE reads set (the
  // bit the firmware raises when it has stopped; which bit signals it is taken from the reference, see the status file). Timeout when
  // it never does, NoSmc on R6xx.
  [[nodiscard]] AmdR600SmcStatus wait_inactive(uint64_t timeout_us = kDefaultTimeoutUs);

 private:
  void set_address(uint32_t address);
  uint32_t read_word_locked(uint32_t address);
  void write_word_locked(uint32_t address, uint32_t value);
  AmdR600SmcStatus check_range(uint32_t address, uint64_t bytes, uint32_t limit) const;

  AmdR600Mmio& mmio_;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_r600
