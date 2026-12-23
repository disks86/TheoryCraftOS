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

// One Fermi GPU, brought up to the level where it is identified and watched (docs/Hardware/Nvidia/NVC0Fermi.md 7.1 steps 1, 3, 4 and the
// read-only part of 5 and 7): the chip from BOOT0 and the byte order, the POST test, every engine out of reset with both interrupt trees
// disarmed, PBUS, PRIVRING and PTIMER, the PCIe set-up, the engine fuses, the memory size, the temperature sensor, the clocks and the
// display masks' owner (whether the display is fused off). The parts that drive the GPU (the BAR spaces, PFIFO, PGRAPH with its firmware
// and golden context, the copy and video engines, the display) are tested parts of the unit that this sequence does not compose yet.
//
// start() fails without leaving anything behind: the engine enables of 0x000200 are restored and the interrupt trees stay disarmed.
// Not synchronized: the owning instance serializes start, stop, suspend, resume and the sensor reads.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTherm.hpp"

namespace hardware::nv_fermi {

struct NvFermiDeviceConfig {
  bool big_endian_host = false;
  bool pcie = true;            // the function has a PCI Express capability (extended tags, 4.2)
};

// Where start() stopped.
enum class NvFermiStartStep : uint8_t { None, Identify, ByteOrder, Post, Pmc, Ptimer, Fuses, Memory, Thermal, Clocks, Done };

class NvFermiDevice {
 public:
  NvFermiDevice(driver::IRegisterSpace& bar0, driver::ITimeSource& time) : bar0_(bar0), time_(time) {}
  NvFermiDevice(const NvFermiDevice&) = delete;
  NvFermiDevice& operator=(const NvFermiDevice&) = delete;

  // The sequence of the file comment. Unsupported for a board that was not POSTed (running the VBIOS init scripts is not part of this
  // unit yet: status file C6); NotFermi, NoDevice, Timeout, DeviceError as the steps report them. `failed_step()` says where.
  [[nodiscard]] NvFermiStatus start(const NvFermiDeviceConfig& config);
  // Disarms both interrupt trees. The engines stay enabled (another driver, or the next start, expects the GPU as the VBIOS left it).
  void stop();
  // After a wake: the PTIMER, PBUS and PRIVRING set-up and the sensor again (the power may have been cut). Same results as start().
  [[nodiscard]] NvFermiStatus resume();

  bool running() const { return running_; }
  NvFermiStartStep failed_step() const { return failed_; }
  const char* status() const { return status_; }

  const NvFermiChip& chip() const { return chip_; }
  uint32_t crystal_khz() const { return crystal_khz_; }
  const NvFermiFb& fb() const { return fb_; }
  const NvFermiEngineFuses& fuses() const { return fuses_; }
  const NvFermiClocks& clocks() const { return clocks_; }
  uint8_t copy_engines() const { return copy_engines_; }
  bool sensor() const { return therm_.calibrated; }
  // The temperature in degrees C. Unsupported without the calibrated sensor (15.6), NoDevice for a GPU that fell off the bus.
  [[nodiscard]] NvFermiStatus temperature(uint32_t* celsius);

 private:
  [[nodiscard]] NvFermiStatus fail(NvFermiStartStep step, NvFermiStatus status, const char* text);
  [[nodiscard]] NvFermiStatus master_setup();

  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  NvFermiDeviceConfig config_;
  NvFermiChip chip_;
  uint32_t crystal_khz_ = 0;
  NvFermiFb fb_;
  NvFermiEngineFuses fuses_;
  NvFermiClocks clocks_;
  NvFermiThermState therm_;
  uint8_t copy_engines_ = 0;
  uint32_t saved_enables_ = 0;
  bool running_ = false;
  NvFermiStartStep failed_ = NvFermiStartStep::None;
  const char* status_ = "not started";
};

}  // namespace hardware::nv_fermi
