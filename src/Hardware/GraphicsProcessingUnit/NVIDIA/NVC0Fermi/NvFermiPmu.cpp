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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFalconInterrupt.hpp"

namespace hardware::nv_fermi {
namespace {

using nv_falcon::NvFalconStatus;

constexpr uint32_t kBar0Bytes = 16u << 20;   // 4.1: the register BAR

nv_falcon::NvFalconConfig pmu_config_or_default(const NvFermiChip& chip) {
  nv_falcon::NvFalconConfig config;
  if (nvf_pmu_falcon_config(chip, &config) != NvFermiStatus::Ok) {
    // GF117: no PMU. The falcon object exists but is never touched (start() refuses first).
    config = nv_falcon::NvFalconConfig{};
    config.engine = nv_falcon::NvFalconEngine::Pmu;
    config.base = kNvfPmuBase;
  }
  return config;
}

bool register_ok(uint32_t address) { return (address & 3) == 0 && address < kBar0Bytes; }

}  // namespace

bool nvf_pmu_present(const NvFermiChip& chip) { return chip.has_pmu(); }

NvFermiStatus nvf_pmu_falcon_config(const NvFermiChip& chip, nv_falcon::NvFalconConfig* out) {
  if (!nvf_pmu_present(chip)) [[unlikely]] return NvFermiStatus::Unsupported;
  nv_falcon::NvFalconConfig config;
  const NvFalconStatus status = nv_falcon::nv_falcon_config(nvf_falcon_chip(chip), nv_falcon::NvFalconEngine::Pmu, nv_falcon::NvFalconEngineSpec{}, &config);
  if (status != NvFalconStatus::Ok) [[unlikely]] return nvf_status_of_falcon(status);
  // The facts of 15.5 / 15.1 / 14.1; the Falcon unit's table must agree with this document.
  if (config.base != kNvfPmuBase || config.pmc_enable != kNvfPmuPmcEnable || config.pmc_interrupt != kNvfPmuPmcInterrupt ||
      config.reset_register != 0) [[unlikely]] {
    return NvFermiStatus::DeviceError;
  }
  *out = config;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_memx_check(ArrayView<const NvFermiMemxOp> ops) {
  if (ops.empty()) [[unlikely]] return NvFermiStatus::BadArgument;
  bool entered = false;
  for (const NvFermiMemxOp& op : ops) {
    switch (op.opcode) {
      case NvFermiMemxOpcode::Enter:
        if (entered) [[unlikely]] return NvFermiStatus::BadArgument;
        entered = true;
        break;
      case NvFermiMemxOpcode::Leave:
        if (!entered) [[unlikely]] return NvFermiStatus::BadArgument;
        entered = false;
        break;
      case NvFermiMemxOpcode::Wr32:
      case NvFermiMemxOpcode::Wait:
        if (!register_ok(op.address)) [[unlikely]] return NvFermiStatus::BadArgument;
        break;
      case NvFermiMemxOpcode::Delay:
      case NvFermiMemxOpcode::Vblank:
        break;
      case NvFermiMemxOpcode::Train:
        return NvFermiStatus::Unsupported;   // 15.5: no body in the GF100/GF119 builds
      default:
        return NvFermiStatus::BadArgument;
    }
  }
  if (entered) [[unlikely]] return NvFermiStatus::BadArgument;   // the frame buffer would stay paused
  return NvFermiStatus::Ok;
}

NvFermiPmu::NvFermiPmu(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiChip& chip)
    : chip_(chip), falcon_(bar0, time, pmu_config_or_default(chip)), legacy_(falcon_, nvf_falcon_chip(chip)) {
  nv_falcon::NvFalconConfig config;
  config_ok_ = nvf_pmu_falcon_config(chip, &config) == NvFermiStatus::Ok;
}

NvFermiStatus NvFermiPmu::start(const NvFermiPmuImages& images) {
  if (!config_ok_) [[unlikely]] return NvFermiStatus::Unsupported;
  if (legacy_.started()) [[unlikely]] return NvFermiStatus::BadArgument;
  if (images.code.empty()) [[unlikely]] return NvFermiStatus::NoFirmware;
  events_ = NvFermiPmuEvents{};
  // 15.5 steps 1-7 (the helper leaves the PMU's interrupts masked on failure).
  const NvFalconStatus status = legacy_.start(images.code, images.data);
  if (status != NvFalconStatus::Ok) [[unlikely]] return nvf_status_of_falcon(status);
  legacy_.set_listener(this);
  return NvFermiStatus::Ok;
}

void NvFermiPmu::stop() {
  if (!legacy_.started()) return;
  legacy_.stop();   // 0x10a014 = 0x60
  legacy_.set_listener(nullptr);
}

uint32_t NvFermiPmu::interrupt() {
  if (!started()) return 0;
  const uint32_t pending = legacy_.service_interrupts(*this);
  if (pending != 0) ++events_.interrupts;
  // 14.2 acknowledges every PMU bit through 0x10a004; the Falcon unit's routine clears 0x10a16c for bit 5 but does not write the bit, so
  // the acknowledgement is made here (status file: integration note for the Falcon unit).
  if ((pending & kNvfPmuAccessFault) != 0) falcon_.write(reg::kFalconIntrAck, kNvfPmuAccessFault);
  if (events_.halted) [[unlikely]] stop();   // the firmware is gone: nothing answers the queues any more
  return pending;
}

void NvFermiPmu::on_message(const nv_falcon::NvFalconPmuMessage& message) {
  ++events_.messages;
  events_.last_message = message;
}

void NvFermiPmu::on_uas_fault(uint32_t status, uint32_t address) {
  ++events_.access_faults;
  events_.fault_address = status & 0xffffff;   // 14.2: 0x10a16c bits 23:0
  events_.fault_data = address;                // 0x10a168
}

void NvFermiPmu::on_mmio_trap(uint32_t address, uint32_t data) {
  ++events_.mmio_traps;
  events_.trap_address = address;
  events_.trap_data = data;
}

void NvFermiPmu::on_other(uint32_t bits) {
  events_.other_bits |= bits;
  events_.halted |= (bits & kNvfPmuHalt) != 0;
}

NvFermiStatus NvFermiPmu::i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value) {
  *value = 0;
  if (!started()) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_status_of_falcon(legacy_.i2c_read8(port, address, reg, value));
}

NvFermiStatus NvFermiPmu::i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync) {
  if (!started()) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_status_of_falcon(legacy_.i2c_write8(port, address, reg, value, sync));
}

NvFermiStatus NvFermiPmu::memx_buffer(uint32_t* base, uint32_t* size) {
  *base = 0;
  *size = 0;
  if (!started()) [[unlikely]] return NvFermiStatus::BadArgument;
  return nvf_status_of_falcon(legacy_.memx_info(nv_falcon::kPmuMemxInfoData, base, size));
}

NvFermiStatus NvFermiPmu::run_memx(ArrayView<const NvFermiMemxOp> ops, nv_falcon::NvFalconMemxResult* result) {
  *result = nv_falcon::NvFalconMemxResult{};
  if (!started()) [[unlikely]] return NvFermiStatus::BadArgument;
  const NvFermiStatus checked = nvf_memx_check(ops);
  if (checked != NvFermiStatus::Ok) [[unlikely]] return checked;
  nv_falcon::NvFalconMemx script(legacy_);
  NvFalconStatus status = script.begin();
  if (status != NvFalconStatus::Ok) [[unlikely]] return nvf_status_of_falcon(status);
  for (const NvFermiMemxOp& op : ops) {
    switch (op.opcode) {
      case NvFermiMemxOpcode::Enter: script.enter(); break;
      case NvFermiMemxOpcode::Leave: script.leave(); break;
      case NvFermiMemxOpcode::Wr32: script.wr32(op.address, op.value); break;
      case NvFermiMemxOpcode::Wait: script.wait(op.address, op.mask, op.value, op.ns); break;
      case NvFermiMemxOpcode::Delay: script.delay(op.ns); break;
      case NvFermiMemxOpcode::Vblank: script.vblank(); break;   // GF119: skipped (an empty operation in its firmware, 15.5)
      case NvFermiMemxOpcode::Train: break;                     // (refused by nvf_memx_check)
    }
  }
  // finish() releases mutex 3 whatever happened; a buffer overflow is OutOfRange, which maps to NoSpace.
  status = script.finish(result);
  return nvf_status_of_falcon(status);
}

}  // namespace hardware::nv_fermi
