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

// The PMU of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md 13.4, 14.2, 15.5), through NvFalcon's legacy PMU (docs/Hardware/Nvidia/Falcon.md
// 7.7, 8.9, 8.10):
//
// - presence: every Fermi chip but GF117 (1.4, 13.4);
// - the bring-up of 15.5 steps 1-7 (stop a running PMU, the PMC bit 13 reset, the scrub wait, data then code by PIO, the start, the two
//   queue registers, the three host interrupts) with the images the owner supplies, and the shutdown of 14.2 (0x10a014 = 0x60);
// - the two queues under the DMEM mutex, the PMU interrupt of 14.2 (access fault, messages, the MMIO trap, a halted firmware) as counted
//   events;
// - the I2C_ process (RD08, WR08 with and without sync) and MEMX scripts (15.5: ENTER, LEAVE, WR32, WAIT, DELAY, VBLANK; TRAIN has no
//   body in the Fermi builds and INFO_TRAIN no use, so both are refused).
//
// The firmware is not part of this unit: nouveau builds it from fuc assembly (`gf100.fuc3`, `gf119.fuc4`) and NVIDIA ships no PMU image for
// Fermi, so there is nothing to load through IFirmwareSource. The owner passes the code and data images (status file, open gap G6).
//
// Not synchronized: the device calls it under its lock (bring-up, stop, the interrupt, every process message).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfPmuBase = 0x10a000;
inline constexpr uint32_t kNvfPmuPmcEnable = 1u << 13;      // 15.1: also the reset of 15.5 step 2
inline constexpr uint32_t kNvfPmuPmcInterrupt = 1u << 24;   // 14.1
inline constexpr uint32_t kNvfPmuHalt = 1u << 4;            // 14.2: the falcon halted (the firmware stopped)

bool nvf_pmu_present(const NvFermiChip& chip);
// The NvFalcon description of the PMU, checked against 15.5 (base 0x10a000, PMC enable bit 13, PMC interrupt bit 24). Unsupported on GF117.
[[nodiscard]] NvFermiStatus nvf_pmu_falcon_config(const NvFermiChip& chip, nv_falcon::NvFalconConfig* out);

// The firmware the owner supplies (G6): code for IMEM, data for DMEM, both little-endian words.
struct NvFermiPmuImages {
  ConstByteView code;
  ConstByteView data;
};

// What the PMU interrupt has delivered since start().
struct NvFermiPmuEvents {
  uint32_t interrupts = 0;          // passes that found a bit pending
  uint32_t messages = 0;            // unsolicited messages from the PMU-to-host queue
  nv_falcon::NvFalconPmuMessage last_message;
  uint32_t access_faults = 0;       // bit 5 with 0x10a16c bit 31
  uint32_t fault_address = 0;       // 0x10a16c bits 23:0 of the last one
  uint32_t fault_data = 0;          // 0x10a168
  uint32_t mmio_traps = 0;          // bit 7
  uint32_t trap_address = 0, trap_data = 0;
  uint32_t other_bits = 0;          // every other bit seen (acknowledged)
  bool halted = false;              // bit 4: the firmware stopped; the PMU is taken down
};

// MEMX script entries (15.5).
enum class NvFermiMemxOpcode : uint8_t { Enter = 1, Leave = 2, Wr32 = 3, Wait = 4, Delay = 5, Vblank = 6, Train = 7 };
struct NvFermiMemxOp {
  NvFermiMemxOpcode opcode = NvFermiMemxOpcode::Delay;
  uint32_t address = 0;   // Wr32, Wait: a BAR0 register (4-byte aligned, below 16 MiB)
  uint32_t value = 0;     // Wr32: the value; Wait: the value wanted under `mask`
  uint32_t mask = 0;      // Wait
  uint32_t ns = 0;        // Wait: the timeout; Delay: the time
};
// BadArgument for an empty script, an opcode outside 1-7, a misaligned or out-of-BAR0 register, LEAVE without ENTER, ENTER inside ENTER or
// ENTER never left (the frame buffer would stay paused); Unsupported for TRAIN (no body in the Fermi firmware, 15.5).
[[nodiscard]] NvFermiStatus nvf_memx_check(ArrayView<const NvFermiMemxOp> ops);

class NvFermiPmu final : private nv_falcon::INvFalconPmuListener {
 public:
  NvFermiPmu(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiChip& chip);
  NvFermiPmu(const NvFermiPmu&) = delete;
  NvFermiPmu& operator=(const NvFermiPmu&) = delete;

  // 15.5 steps 1-7. Unsupported on GF117, NoFirmware without a code image, BadArgument when already started, NoSpace for an image above
  // the IMEM or DMEM size HWCFG reports, Timeout when the PMU stays busy, the scrub never ends or the queues are never published,
  // DeviceError for queues that do not fit in DMEM, NoDevice for a GPU that reads all-ones. On failure the PMU is left stopped.
  [[nodiscard]] NvFermiStatus start(const NvFermiPmuImages& images);
  // 14.2 shutdown: 0x10a014 = 0x60.
  void stop();
  bool started() const { return config_ok_ && legacy_.started(); }
  uint32_t send_base() const { return legacy_.send_base(); }
  uint32_t receive_base() const { return legacy_.receive_base(); }

  // The PMU interrupt (14.2, 15.5 receive). Returns the bits that were pending; a halt takes the PMU down (started() false).
  uint32_t interrupt();
  const NvFermiPmuEvents& events() const { return events_; }

  // I2C_ process (15.5): data0 = port << 24 | address << 14 | register. BadArgument when not started or for an address above 10 bits,
  // DeviceError when the firmware reports a failed transfer, Timeout without a reply, NoSpace when the host-to-PMU queue stays full.
  [[nodiscard]] NvFermiStatus i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value);
  [[nodiscard]] NvFermiStatus i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync);
  // MEMX INFO_DATA: the script buffer in DMEM.
  [[nodiscard]] NvFermiStatus memx_buffer(uint32_t* base, uint32_t* size);
  // A MEMX script (nvf_memx_check first): INFO, the script written under mutex 3, EXEC and its reply. NoSpace when it does not fit in the
  // script buffer. `result` gets the DMEM range, the time between ENTER and LEAVE and the input word of the reply.
  [[nodiscard]] NvFermiStatus run_memx(ArrayView<const NvFermiMemxOp> ops, nv_falcon::NvFalconMemxResult* result);

 private:
  void on_message(const nv_falcon::NvFalconPmuMessage& message) override;
  void on_uas_fault(uint32_t status, uint32_t address) override;
  void on_mmio_trap(uint32_t address, uint32_t data) override;
  void on_other(uint32_t bits) override;

  NvFermiChip chip_;
  bool config_ok_ = false;
  nv_falcon::NvFalcon falcon_;
  nv_falcon::NvFalconLegacyPmu legacy_;
  NvFermiPmuEvents events_;
};

}  // namespace hardware::nv_fermi
