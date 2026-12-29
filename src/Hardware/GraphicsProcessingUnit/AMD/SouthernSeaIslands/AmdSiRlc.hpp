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

// The RLC of the GFX6 / GFX7 graphics block (docs/Hardware/AMD/SouthernSeaIslands.md section 7.7): stop (with the serdes idle waits),
// soft reset, the load-balancer and microcode registers, the microcode load (GFX6 address before every word; GFX7 auto-increment with the
// version written last), the load-balancing-per-watt rule, Bonaire's RLC_DRIVER_DMA_STATUS, start.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"

namespace hardware::amd_si {

// 7.7 step 3: power and clock gating are initialised between the reset and the RLC registers (section 15). The gating code implements
// this; with none given, the step does nothing (gating stays as the reset left it).
class IAmdSiRlcGating {
 public:
  virtual void init_gating() = 0;

 protected:
  IAmdSiRlcGating() = default;
  ~IAmdSiRlcGating() = default;   // not virtual and not public: the kernel has no operator delete (DriverArchitecture.md 8)
};

struct RlcStopResult {
  // GFX6: both RLC_SERDES_MASTER_BUSY registers read 0. GFX7: every SE / SH CU-master wait and the non-CU wait came within the time-out.
  // The drivers carry on either way; the unit reports it.
  bool serdes_idle = true;
};

enum class RlcStartStatus : uint8_t {
  Started,
  NoFirmware,   // no RLC image loaded
  BadSize,      // the image has no words (the instruction-memory size is validated for legacy files by the parser, 8.1)
};
const char* rlc_start_status_name(RlcStartStatus status);

struct RlcStartResult {
  RlcStartStatus status = RlcStartStatus::NoFirmware;
  RlcStopResult stop;
  bool load_balancing = false;   // GFX6 with DDR3 memory (7.7 step 6)
  uint32_t words = 0;
};

// 7.7 step 6: load balancing per watt only with DDR3 (MC_SEQ_MISC0 bits 31:28 = 0xB), and never on GFX7.
bool rlc_load_balancing(Generation generation, uint32_t mc_seq_misc0);

class AmdSiRlc {
 public:
  AmdSiRlc(AmdSiRegisterAccess& access, Chip chip) : access_(access), chip_(chip) {}
  AmdSiRlc(const AmdSiRlc&) = delete;
  AmdSiRlc& operator=(const AmdSiRlc&) = delete;

  // 7.7 step 1 (and on GFX7 the CGCG / CGLS clear that follows it).
  RlcStopResult stop();
  // 7.7 step 2.
  void reset();
  // 7.7 steps 1 to 7: stop, reset, gating (hook), registers, microcode, load balancing, enable. Nothing is written when the image is missing
  // or empty.
  [[nodiscard]] RlcStartResult start(const AmdSiFirmwareImage& image, uint32_t mc_seq_misc0, IAmdSiRlcGating* gating);
  // Whether RLC_CNTL.RLC_ENABLE is set.
  [[nodiscard]] bool running();

 private:
  void set_context_interrupts(bool enable);
  void load_microcode(const AmdSiFirmwareImage& image);

  AmdSiRegisterAccess& access_;
  Chip chip_;
};

}  // namespace hardware::amd_si
