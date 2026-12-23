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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevinit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmcInterrupt.hpp"

namespace hardware::nv_fermi {

namespace {
constexpr uint32_t kPmcEnable = 0x000200;
constexpr uint32_t kStraps = 0x101000;
}  // namespace

NvFermiStatus NvFermiDevice::fail(NvFermiStartStep step, NvFermiStatus status, const char* text) {
  // Roll back what start() changed: the interrupt trees disarmed and the engines as they were found.
  if (step > NvFermiStartStep::Pmc && status != NvFermiStatus::NoDevice) {
    nvf_pmc_interrupt_disarm(bar0_);
    bar0_.write32(kPmcEnable, saved_enables_);
  }
  failed_ = step;
  status_ = text;
  running_ = false;
  return status;
}

NvFermiStatus NvFermiDevice::master_setup() {
  nvf_pmc_interrupt_disarm(bar0_);
  nvf_pbus_init(bar0_);
  nvf_privring_init(chip_, bar0_);
  return nvf_ptimer_init(bar0_, crystal_khz_);
}

NvFermiStatus NvFermiDevice::start(const NvFermiDeviceConfig& config) {
  if (running_) return NvFermiStatus::Ok;
  config_ = config;
  failed_ = NvFermiStartStep::None;

  // 7.1 step 1.
  NvFermiStatus status = nvf_identify(bar0_, &chip_);
  if (status != NvFermiStatus::Ok) [[unlikely]] {
    return fail(NvFermiStartStep::Identify, status, status == NvFermiStatus::NoDevice ? "no device: BAR0 reads all-ones" : "not a Fermi chip");
  }
  status = nvf_set_byte_order(bar0_, config.big_endian_host);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::ByteOrder, status, "the byte order switch did not take");
  // Step 2: the board must have been POSTed (by the VGA BIOS or the system firmware).
  bool needs_post = false;
  status = nvf_needs_post(chip_, bar0_, &needs_post);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Post, status, "no device: BAR0 reads all-ones");
  if (needs_post) [[unlikely]] {
    return fail(NvFermiStartStep::Post, NvFermiStatus::Unsupported, "not posted: running the VBIOS init scripts is not implemented");
  }
  // Steps 3 and 4.
  saved_enables_ = bar0_.read32(kPmcEnable);
  status = nvf_pmc_enable_all(bar0_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Pmc, status, "no device: the engine enables read all-ones");
  crystal_khz_ = nvf_crystal_khz(bar0_.read32(kStraps));
  status = master_setup();
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Ptimer, status, "PTIMER could not be programmed");
  nvf_pcie_init(bar0_, config.pcie);
  fuses_ = nvf_engine_fuses(bar0_);
  if (fuses_.raw == 0xffffffffu) [[unlikely]] return fail(NvFermiStartStep::Fuses, NvFermiStatus::NoDevice, "no device: the fuses read all-ones");
  copy_engines_ = nvf_usable_copy_engines(chip_, fuses_);
  // Step 5, read-only: the memory size and layout.
  status = nvf_fb_detect(chip_, bar0_, &fb_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Memory, status, "the memory configuration could not be read");
  // Step 7, read-only: the sensor and the clocks the VBIOS set.
  status = nvf_therm_init(bar0_, time_, &therm_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Thermal, status, "the temperature sensor could not be set up");
  status = nvf_clock_read_all(chip_, bar0_, crystal_khz_, &clocks_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Clocks, status, "the clocks could not be read");
  failed_ = NvFermiStartStep::Done;
  running_ = true;
  status_ = "identified: engines, memory size, sensor and clocks read (not driven)";
  return NvFermiStatus::Ok;
}

void NvFermiDevice::stop() {
  if (!running_) return;
  nvf_pmc_interrupt_disarm(bar0_);
  running_ = false;
  status_ = "stopped";
}

NvFermiStatus NvFermiDevice::resume() {
  if (!running_) return NvFermiStatus::BadArgument;
  if (bar0_.read32(0x000000) == 0xffffffffu) [[unlikely]] return fail(NvFermiStartStep::Identify, NvFermiStatus::NoDevice, "lost: BAR0 reads all-ones after the wake");
  saved_enables_ = bar0_.read32(kPmcEnable);   // a failure below leaves the engines as the wake found them
  NvFermiStatus status = nvf_set_byte_order(bar0_, config_.big_endian_host);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::ByteOrder, status, "the byte order switch did not take after the wake");
  status = nvf_pmc_enable_all(bar0_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Pmc, status, "lost: the engine enables read all-ones after the wake");
  status = master_setup();
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Ptimer, status, "PTIMER could not be programmed after the wake");
  nvf_pcie_init(bar0_, config_.pcie);
  status = nvf_therm_init(bar0_, time_, &therm_);
  if (status != NvFermiStatus::Ok) [[unlikely]] return fail(NvFermiStartStep::Thermal, status, "the temperature sensor could not be set up after the wake");
  status_ = "identified: resumed";
  return NvFermiStatus::Ok;
}

NvFermiStatus NvFermiDevice::temperature(uint32_t* celsius) {
  *celsius = 0;
  if (!running_) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_therm_temperature(bar0_, therm_, celsius);
}

}  // namespace hardware::nv_fermi
