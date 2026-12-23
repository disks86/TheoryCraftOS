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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclInstance.hpp"
#include "Hardware/Iommu/DmaOwnership.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_icl {

using intel_mem::MemStatus;

const char* gt_failure_text(IclGtStep step) {
  switch (step) {
    case IclGtStep::None: return "start failed";
    case IclGtStep::Identify: return "start failed: pre-production stepping";
    case IclGtStep::Topology: return "start failed: forcewake or fuses";
    case IclGtStep::Clocks: return "start failed: timestamp clocks";
    case IclGtStep::Sanitize: return "start failed: full GT reset of the firmware's engines";
    case IclGtStep::InterruptReset: return "start failed: interrupt reset";
    case IclGtStep::Memory: return "start failed: GGTT and stolen memory probe";
    case IclGtStep::Buffers: return "start failed: out of memory";
    case IclGtStep::BringUp: return "start failed: GT bring-up";
    case IclGtStep::Interrupts: return "start failed: interrupts";
    case IclGtStep::Rc6: return "start failed: RC6";
    case IclGtStep::Rps: return "start failed: RPS";
    case IclGtStep::Running: return "running";
  }
  return "start failed";
}

// ---------------------------------------------------------------- probe

const char* IntelIclProbe::name() const { return owner_.name(); }
const char* IntelIclProbe::status() const { return owner_.status(); }
bool IntelIclProbe::start() { return owner_.gt() && owner_.gt()->running(); }
bool IntelIclProbe::resume() { return owner_.gt() && owner_.gt()->running(); }
uint64_t IntelIclProbe::vram_bytes() const {
  IntelIclInstance& owner = owner_;
  return owner.gt() ? owner.gt()->memory().stolen.stolen_bytes : 0;
}

// ---------------------------------------------------------------- instance

const char* IntelIclInstance::name() const {
  if (!device_.valid()) return "Intel Gen11 graphics";
  return device_.id->name[0] != '\0' ? device_.id->name : device_.facts().name;
}

bool IntelIclInstance::fail(const char* status) {
  status_ = status;
  // The line was attached with the GT as its context: detach it while gt_ still names that object (detach matches routine and
  // context), so that no core can enter the fast routine of a GT that is being destroyed.
  detach_interrupt();
  gt_ = UniquePointer<IntelIclGt>();
  release_function();
  return false;
}

void IntelIclInstance::release_function() {
  if (dma_claimed_) release_device_dma(context_.pci_device.address);
  dma_claimed_ = false;
  if (command_changed_ && config_.valid()) pci_restore_command(config_, saved_command_);
  command_changed_ = false;
}

// 14.1: one MSI vector. Without interrupt lines, a message line, an MSI capability or an addressable boot core the unit polls.
bool IntelIclInstance::attach_interrupt() {
  driver::IInterruptLines* lines = context_.services.interrupts;
  if (!lines || !context_.services.pci) return false;
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value()) return false;
  const uint64_t destination = destination_.has_value() ? destination_.value() : kernel::core_hardware_id(0);
  msi_.emplace(*context_.services.pci, context_.pci_device.address, destination);
  if (!msi_.value().program_message(message.value().vector)) {
    msi_.reset();
    return false;
  }
  // A message is an edge: one per message the device sends.
  if (!lines->attach(message.value().number, false, true, &IntelIclGt::fast_routine, gt_.get(), "intel-icl")) {
    msi_.reset();
    return false;
  }
  line_ = message.value().number;
  line_attached_ = true;
  return true;
}

void IntelIclInstance::detach_interrupt() {
  if (line_attached_ && context_.services.interrupts) context_.services.interrupts->detach(line_, &IntelIclGt::fast_routine, gt_.get());
  line_attached_ = false;
  msi_.reset();   // MSI off, the legacy pin back
}

bool IntelIclInstance::start() {
  if (gt_) [[unlikely]] return true;
  const driver::DriverServices& services = context_.services;
  if (!context_.is_pci() || !services.pci || !services.allocator || !services.time) [[unlikely]] return fail("missing services");
  config_ = IntelIclPciConfig(*services.pci, context_.pci_device.address);
  // 7.1 step 2 (the configuration space is the authority: the bind context's copy could be stale).
  const uint32_t ids = config_.read32(kPciVendorDevice);
  if (ids == 0xFFFFFFFFu) [[unlikely]] return fail("the function does not answer");
  const uint8_t revision = static_cast<uint8_t>(config_.read8(kPciRevisionClass));
  const IdentifyResult identified = identify(static_cast<uint16_t>(ids), static_cast<uint16_t>(ids >> 16), revision, &device_);
  if (identified == IdentifyResult::NotGen11) [[unlikely]] return fail("not a Gen11 device");
  if (identified == IdentifyResult::PreProduction) [[unlikely]] return fail("pre-production Ice Lake (revision below 7)");
  // 4: BAR 0 is 16 MiB (registers, then the GGTT); BAR 2 the aperture (it may be unassigned).
  uint64_t bar0_bytes = 0, bar2_bytes = 0;
  if (!pci_memory_bar_base(config_, kBarMmio, &bar0_) || !pci_memory_bar_size(config_, kBarMmio, &bar0_bytes)) [[unlikely]] {
    return fail("BAR 0 not assigned");
  }
  if (bar0_bytes != kBar0Bytes) [[unlikely]] return fail("BAR 0 is not 16 MiB");
  if (!pci_memory_bar_size(config_, kBarAperture, &bar2_bytes)) bar2_bytes = 0;
  // 7.1 step 1.
  if (!pci_enable_device(config_, &saved_command_)) [[unlikely]] return fail("memory decoding would not switch on");
  command_changed_ = true;
  driver::IRegisterSpace* mmio = driver::driver_register_space(services, bar0_, kMmioBytes, mmio_storage_);
  driver::IRegisterSpace* gtt = driver::driver_register_space(services, bar0_ + kGttWindowOffset, kGttWindowBytes, gtt_storage_);
  if (!mmio || !gtt) [[unlikely]] return fail("BAR 0 not mapped");
  claim_device_dma(context_.pci_device.address);   // before the device gets its first address (DriverArchitecture.md 3.10)
  dma_claimed_ = true;

  IclGtResources resources;
  resources.device = device_;
  resources.mmio = mmio;
  resources.gtt = gtt;
  resources.bus.bar0_bytes = bar0_bytes;
  resources.bus.bar2_bytes = bar2_bytes;
  resources.bus.config = &config_;
  resources.time = services.time;
  resources.allocator = services.allocator;
  gt_ = UniquePointer<IntelIclGt>::make(*services.allocator, resources, options_);
  if (!gt_) [[unlikely]] return fail("out of memory");
  // 7.1 step 6: the handler installed and MSI on before the interrupts are enabled (step 13).
  const bool delivered = attach_interrupt();
  const MemStatus st = gt_->start(delivered);
  if (st != MemStatus::Ok) [[unlikely]] {
    const IclGtStep step = gt_->failed_step();
    return fail(gt_failure_text(step == IclGtStep::None && st == MemStatus::OutOfMemory ? IclGtStep::Buffers : step));
  }
  status_ = delivered ? "running" : "running (polling: no message interrupt)";
  return true;
}

void IntelIclInstance::stop() {
  if (!gt_) return;
  detach_interrupt();   // no core is in the fast routine after this
  gt_ = UniquePointer<IntelIclGt>();
  release_function();
  status_ = "stopped";
}

bool IntelIclInstance::suspend() {
  if (!gt_) return true;
  const MemStatus st = gt_->suspend(kSuspendDrainUs);
  if (st != MemStatus::Ok) [[unlikely]] status_ = "suspended (the GT did not answer)";
  else status_ = "suspended";
  return true;   // the device is quiet either way: interrupts reset, engines stopped
}

bool IntelIclInstance::resume() {
  if (!gt_) return true;
  if (gt_->resume() != MemStatus::Ok) [[unlikely]] {
    status_ = "lost on resume";
    return false;
  }
  status_ = line_attached_ ? "running" : "running (polling: no message interrupt)";
  return true;
}

}  // namespace hardware::intel_icl
