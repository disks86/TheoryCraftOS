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

// The PMU (PDAEMON) of the GT215 family and MCP89 (docs/Hardware/Nvidia/NV50Tesla.md 15.3, "PMU"): a falcon at 0x10a000, reset through
// 0x022210 bit 0, interrupting through PMC INTR_0 bit 18. The Falcon unit's NvFalconLegacyPmu runs the sequences of 15.3 (steps 1-7 of
// the boot, the two 16-byte message queues under the 0x10a580 data-port lock, the process messages); this file decides when the PMU is
// brought up, owns the falcon objects, takes the PMU's interrupt from the device's deferred pass and counts what it delivered, and
// offers the I2C_ and MEMX processes to the device.
//
// Firmware. The PMU runs nvkm's own microcode (pmu/fuc/gt215.fuc3), which nvkm assembles into the driver: it is neither in the document
// nor in linux-firmware, so the owner passes the code and data images in (Nv50FalconFirmware::pmu_code / pmu_data). Without them the PMU
// is not touched (state NoFirmware) and nothing that needs it (the MEMX memory reclock of 15.6) is offered.
//
// Not synchronized: the device calls everything under its lock, the interrupt handler included (from the deferred pass).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kNv50PmuBase = 0x10a000;       // 15.3
inline constexpr uint32_t kNv50PmuReset = 0x022210;      // 15.3 step 2: bit 0 toggled
inline constexpr uint32_t kNv50PmuInterrupt = 1u << 18;  // 14.1 / 5.1: PMC INTR_0 bit 18 on the GT215 family

// Whether the chip has the PMU of 15.3 (GT215, GT216, GT218, MCP89) and it is present after the unit fuses.
bool nv50_pmu_present(const Nv50Chip& chip, Nv50EngineSet engines);

enum class Nv50PmuState : uint8_t {
  Absent,       // not a GT215-family chip or MCP89
  NoFirmware,   // the owner passed no code image
  Failed,       // the boot of 15.3 failed (last_status() says why); the PMU is held in reset
  Running,
  Stopped,      // stop() ran: interrupts masked (and, with hold_in_reset, held in reset); start() boots it again
};
const char* nv50_pmu_state_name(Nv50PmuState state);

// What the PMU interrupt delivered since start().
struct Nv50PmuEvents {
  uint64_t interrupts = 0;        // intr() calls that found something pending
  uint64_t messages = 0;          // messages from the PMU no call was waiting for
  uint64_t uas_faults = 0;        // bit 5 with 0x10a16c bit 31
  uint64_t mmio_traps = 0;        // bit 7
  uint32_t other_bits = 0;        // any other enabled bits, ORed (acknowledged; only 5-7 are enabled, step 7)
  nv_falcon::NvFalconPmuMessage last_message;
  uint32_t last_fault_status = 0, last_fault_address = 0;
  uint32_t last_trap_address = 0, last_trap_data = 0;
};

class Nv50Pmu final : private nv_falcon::INvFalconPmuListener {
 public:
  Nv50Pmu(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time);
  ~Nv50Pmu() { stop(true); }
  Nv50Pmu(const Nv50Pmu&) = delete;
  Nv50Pmu& operator=(const Nv50Pmu&) = delete;

  // 15.3 PMU steps 1-7 with the owner's images: a running PMU is stopped first (interrupts masked, idle awaited), reset through 0x022210,
  // the scrubbing awaited, data then code uploaded, started, both queue registers awaited, interrupts 5-7 enabled. Ok: Running. An empty
  // code image: NoFirmware, nothing written. Any other failure: Failed, the PMU masked and held in reset.
  [[nodiscard]] nv_falcon::NvFalconStatus start(ConstByteView code, ConstByteView data);
  // 15.3 "Stop": 0x10a014 = 0x60. `hold_in_reset`: then 0x022210 bit 0 cleared as well (the device's stop and suspend: nothing keeps
  // running for a driver that is gone; start() boots it again from step 1).
  void stop(bool hold_in_reset);

  Nv50PmuState state() const { return state_; }
  nv_falcon::NvFalconStatus last_status() const { return last_status_; }
  bool running() const { return state_ == Nv50PmuState::Running; }
  const Nv50PmuEvents& events() const { return events_; }

  // The PMU interrupt (PMC bit 18): every pending bit handled and acknowledged by NvFalconLegacyPmu (messages drained, the access fault
  // and the MMIO trap read). False when the PMU is not running, nothing was pending, or the registers read all-ones.
  [[nodiscard]] bool intr();

  // The I2C_ process (15.3 table): one byte from / to a device on an I2C port the PMU drives. Not running: BadArgument.
  [[nodiscard]] nv_falcon::NvFalconStatus i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value);
  [[nodiscard]] nv_falcon::NvFalconStatus i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync);
  // MEMX INFO (15.3 table): the script area (`train` false) or the training result area.
  [[nodiscard]] nv_falcon::NvFalconStatus memx_info(bool train, uint32_t* base, uint32_t* size);
  // The PMU for a MEMX script (NvFalconMemx, 15.6); null while it is not running.
  nv_falcon::NvFalconLegacyPmu* legacy() { return running() ? &pmu_ : nullptr; }

 private:
  void on_message(const nv_falcon::NvFalconPmuMessage& message) override;
  void on_uas_fault(uint32_t status, uint32_t address) override;
  void on_mmio_trap(uint32_t address, uint32_t data) override;
  void on_other(uint32_t bits) override;
  [[nodiscard]] nv_falcon::NvFalconStatus check_running() const;

  Nv50Chip chip_;
  nv_falcon::NvFalconChip fchip_;
  nv_falcon::NvFalconConfig config_;
  bool configured_ = false;
  nv_falcon::NvFalcon falcon_;
  nv_falcon::NvFalconLegacyPmu pmu_;
  Nv50PmuState state_ = Nv50PmuState::Absent;
  nv_falcon::NvFalconStatus last_status_ = nv_falcon::NvFalconStatus::Ok;
  Nv50PmuEvents events_;
};

}  // namespace hardware::nv_nv50
