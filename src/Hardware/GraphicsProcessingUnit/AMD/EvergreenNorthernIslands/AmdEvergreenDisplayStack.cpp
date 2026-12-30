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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDisplayStack.hpp"

namespace hardware::amd_evergreen {

bool AmdEvergreenDisplayLinks::Ddc::transfer(ArrayView<Message> messages) {
  if (device_ == nullptr || !lines_.valid) [[unlikely]] return false;
  amd_radeon::AmdRadeonBitBangI2c bus(*device_, lines_);
  return bus.transfer(messages);
}

AmdEvergreenDisplayLinks::AmdEvergreenDisplayLinks(allocators::IAllocator& allocator, amd_radeon::AmdRadeonRegisterAccess& access,
                                                   const AmdEvergreenOutputs& outputs, AtomBios* atom, IAtomHost* host)
    : allocator_(allocator), access_(access), outputs_(outputs), atom_(atom), host_(host), device_(access, nullptr, nullptr) {}

bool AmdEvergreenDisplayLinks::build() {
  for (uint32_t i = 0; i < outputs_.count && i < kMaxOutputs; ++i) {
    const AmdEvergreenOutput& o = outputs_.outputs[i];
    if (o.has_ddc) ddc_[i].bind(&device_, o.ddc);
    if (o.router_usable()) router_[i].bind(&device_, o.router_lines);
    // DisplayPort connectors, and connectors behind a DP bridge (the bridge's I2C record is its AUX channel), get an AUX engine.
    if (!(o.displayport() || o.dp_bridge()) || !o.has_ddc) continue;
    if (access_.chip().dce5()) {
      native_[i] = UniquePointer<amd_radeon::AmdRadeonNativeAux>::make(allocator_, access_, o.ddc_id, o.ddc.mask_clk_reg,
                                                                      o.hpd == amd_radeon::kAtomNoHpd ? uint8_t{0xFF} : o.hpd);
      if (!native_[i]) [[unlikely]] return false;
      if (!native_[i]->usable()) native_[i].reset();   // an id without an engine: the connector has no AUX
      continue;
    }
#if defined(__x86_64__)
    if (atom_ != nullptr && host_ != nullptr) {
      atom_aux_[i] = UniquePointer<AmdAux>::make(allocator_, *host_, *atom_, o.ddc_id, amd_radeon::atom_aux_hpd(access_.chip(), o.hpd));
      if (!atom_aux_[i]) [[unlikely]] return false;
    }
#endif
  }
  return true;
}

II2cBus* AmdEvergreenDisplayLinks::ddc(uint32_t output) {
  return output < outputs_.count && output < kMaxOutputs && outputs_.outputs[output].has_ddc ? &ddc_[output] : nullptr;
}

II2cBus* AmdEvergreenDisplayLinks::router(uint32_t output) {
  return output < outputs_.count && output < kMaxOutputs && outputs_.outputs[output].router_usable() ? &router_[output] : nullptr;
}

IDpcdAux* AmdEvergreenDisplayLinks::aux(uint32_t output) {
  if (output >= outputs_.count || output >= kMaxOutputs) [[unlikely]] return nullptr;
  if (native_[output]) return native_[output].get();
#if defined(__x86_64__)
  if (atom_aux_[output]) return atom_aux_[output].get();
#endif
  return nullptr;
}

II2cBus* AmdEvergreenDisplayLinks::aux_i2c(uint32_t output) {
  if (output >= outputs_.count || output >= kMaxOutputs) [[unlikely]] return nullptr;
  if (native_[output]) return native_[output].get();
#if defined(__x86_64__)
  if (atom_aux_[output]) return atom_aux_[output].get();
#endif
  return nullptr;
}

const char* display_status_name(DisplayStatus status) {
  switch (status) {
    case DisplayStatus::Ok: return "ok";
    case DisplayStatus::NoRunner: return "no ATOM interpreter";
    case DisplayStatus::NoBios: return "no usable BIOS";
    case DisplayStatus::NoOutputs: return "no display outputs";
    case DisplayStatus::NoMemory: return "out of memory";
    case DisplayStatus::NoMonitor: return "no monitor";
  }
  return "unknown";
}

DisplayStatus AmdEvergreenDisplayStack::start(const AmdEvergreenDisplayInputs& in) {
  stop();
  if (in.runner == nullptr) [[unlikely]] return DisplayStatus::NoRunner;
  if (in.device == nullptr || in.device->hardware() == nullptr) [[unlikely]] return DisplayStatus::NoBios;
  AmdEvergreenDevice& device = *in.device;
  AmdEvergreenHardware& hw = *device.hardware();
  allocators::IAllocator& allocator = device.allocator();
  if (image_.open(in.bios) != amd_atom::AtomError::None) [[unlikely]] return DisplayStatus::NoBios;
  AmdEvergreenKmsConfig config;
  if (!read_kms_config(image_, device.chip(), &config)) [[unlikely]] return DisplayStatus::NoBios;
  // The object-table walk's scratch is large (about 6 KB): the heap, not the kernel stack.
  UniquePointer<amd_atom::AtomDisplayPaths> paths = UniquePointer<amd_atom::AtomDisplayPaths>::make(allocator);
  outputs_ = UniquePointer<AmdEvergreenOutputs>::make(allocator);
  if (!paths || !outputs_) [[unlikely]] {
    stop();
    return DisplayStatus::NoMemory;
  }
  if (read_outputs(image_, device.chip(), in.board, *paths, outputs_.get()) != OutputsStatus::Ok || outputs_->count == 0) [[unlikely]] {
    stop();
    return DisplayStatus::NoOutputs;
  }
  links_ = UniquePointer<AmdEvergreenDisplayLinks>::make(allocator, allocator, hw.windows, *outputs_, in.atom, in.atom_host);
  if (!links_ || !links_->build()) [[unlikely]] {
    stop();
    return DisplayStatus::NoMemory;
  }
  kms_ = UniquePointer<AmdEvergreenKms>::make(allocator, hw, *in.runner, allocator, image_, *links_, device.audio(), *outputs_, config);
  if (!kms_) [[unlikely]] {
    stop();
    return DisplayStatus::NoMemory;
  }
  screen_ = UniquePointer<AmdEvergreenScreen>::make(allocator, *kms_, device, in.memory, in.name);
  if (!screen_) [[unlikely]] {
    stop();
    return DisplayStatus::NoMemory;
  }
  device_ = &device;
  device.set_display(kms_.get());
  if (!screen_->initialize()) return DisplayStatus::NoMonitor;
  // The firmware's heads are off now: a clock change that waited for them may run.
  (void)device.pm_apply();
  return DisplayStatus::Ok;
}

void AmdEvergreenDisplayStack::stop() {
  if (screen_) screen_->shutdown();
  if (device_) device_->set_display(nullptr);
  device_ = nullptr;
  screen_.reset();
  kms_.reset();
  links_.reset();
  outputs_.reset();
}

void AmdEvergreenDisplayStack::suspend() {
  if (screen_) screen_->suspend();
}

bool AmdEvergreenDisplayStack::resume() { return screen_ ? screen_->resume() : true; }

}  // namespace hardware::amd_evergreen
