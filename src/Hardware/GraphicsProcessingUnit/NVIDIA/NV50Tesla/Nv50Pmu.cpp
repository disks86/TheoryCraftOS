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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmu.hpp"

namespace hardware::nv_nv50 {
namespace {

namespace fc = nv_falcon;
using FS = fc::NvFalconStatus;

fc::NvFalconChip falcon_chip_of(uint32_t chipset) {
  fc::NvFalconChip chip;
  if (!fc::nv_falcon_chip(chipset, &chip)) chip = fc::NvFalconChip{};
  return chip;
}

fc::NvFalconConfig pmu_config_of(const fc::NvFalconChip& chip) {
  fc::NvFalconConfig config;
  if (fc::nv_falcon_config(chip, fc::NvFalconEngine::Pmu, fc::NvFalconEngineSpec{}, &config) != FS::Ok) config = fc::NvFalconConfig{};
  return config;
}

}  // namespace

bool nv50_pmu_present(const Nv50Chip& chip, Nv50EngineSet engines) { return chip.gt215_family && nv50_has(engines, Nv50Engine::Pmu); }

const char* nv50_pmu_state_name(Nv50PmuState state) {
  switch (state) {
    case Nv50PmuState::Absent: return "absent";
    case Nv50PmuState::NoFirmware: return "no firmware";
    case Nv50PmuState::Failed: return "failed";
    case Nv50PmuState::Running: return "running";
    case Nv50PmuState::Stopped: return "stopped";
  }
  return "?";
}

Nv50Pmu::Nv50Pmu(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time)
    : chip_(chip),
      fchip_(falcon_chip_of(chip.chipset)),
      config_(pmu_config_of(fchip_)),
      falcon_(bar0, time, config_),
      pmu_(falcon_, fchip_) {
  // The two documents must agree on the PMU's place (NV50Tesla.md 15.3, Falcon.md 7.7): base 0x10a000, reset 0x022210, PMC bit 18.
  configured_ = chip_.gt215_family && fchip_.gt215_pmu && config_.base == kNv50PmuBase && config_.reset_register == kNv50PmuReset &&
                config_.pmc_interrupt == kNv50PmuInterrupt;
}

FS Nv50Pmu::start(ConstByteView code, ConstByteView data) {
  events_ = Nv50PmuEvents{};
  if (!configured_) [[unlikely]] {
    state_ = Nv50PmuState::Absent;
    return last_status_ = FS::Unsupported;
  }
  if (code.empty()) {   // (an ordinary outcome: the owner has no PMU microcode)
    state_ = Nv50PmuState::NoFirmware;
    return last_status_ = FS::NoFirmware;
  }
  pmu_.set_listener(this);
  const FS status = pmu_.start(code, data);
  last_status_ = status;
  if (status != FS::Ok) [[unlikely]] {
    // Nothing left that can interrupt or run: masked, and held in reset.
    falcon_.disable_interrupts();
    falcon_.pmc_enable(false);
    state_ = Nv50PmuState::Failed;
    return status;
  }
  state_ = Nv50PmuState::Running;
  return FS::Ok;
}

void Nv50Pmu::stop(bool hold_in_reset) {
  if (!configured_) return;
  const bool booted = state_ == Nv50PmuState::Running;
  if (booted) pmu_.stop();
  // A PMU this object never took out of reset (absent, no firmware, already stopped) is not written to.
  if (hold_in_reset && (booted || state_ == Nv50PmuState::Failed)) falcon_.pmc_enable(false);
  if (booted) state_ = Nv50PmuState::Stopped;
}

FS Nv50Pmu::check_running() const { return running() ? FS::Ok : FS::BadArgument; }

bool Nv50Pmu::intr() {
  if (!running()) return false;
  const uint32_t pending = pmu_.service_interrupts(*this);
  if (pending == 0) return false;
  ++events_.interrupts;
  return true;
}

void Nv50Pmu::on_message(const fc::NvFalconPmuMessage& message) {
  ++events_.messages;
  events_.last_message = message;
}

void Nv50Pmu::on_uas_fault(uint32_t status, uint32_t address) {
  ++events_.uas_faults;
  events_.last_fault_status = status;
  events_.last_fault_address = address;
}

void Nv50Pmu::on_mmio_trap(uint32_t address, uint32_t data) {
  ++events_.mmio_traps;
  events_.last_trap_address = address;
  events_.last_trap_data = data;
}

void Nv50Pmu::on_other(uint32_t bits) {
  events_.other_bits |= bits;
}

FS Nv50Pmu::i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value) {
  const FS status = check_running();
  if (status != FS::Ok) [[unlikely]] return status;
  return pmu_.i2c_read8(port, address, reg, value);
}

FS Nv50Pmu::i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync) {
  const FS status = check_running();
  if (status != FS::Ok) [[unlikely]] return status;
  return pmu_.i2c_write8(port, address, reg, value, sync);
}

FS Nv50Pmu::memx_info(bool train, uint32_t* base, uint32_t* size) {
  const FS status = check_running();
  if (status != FS::Ok) [[unlikely]] return status;
  return pmu_.memx_info(train ? fc::kPmuMemxInfoTrain : fc::kPmuMemxInfoData, base, size);
}

}  // namespace hardware::nv_nv50
