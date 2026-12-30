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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xWords.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::amd_navi1x {
namespace {

constexpr uint64_t kPage = 4096;
// The bus-address ring keeps its two pointer copies right after the ring (amd_core's IhRingConfig::bus_address): one more page.
constexpr uint64_t kBusRingBytes = kIhRingBytes + kPage;

}  // namespace

const char* interrupts_status_name(InterruptsStatus status) {
  switch (status) {
    case InterruptsStatus::kOk: return "ok";
    case InterruptsStatus::kBadSetup: return "bad setup";
    case InterruptsStatus::kNoMemory: return "out of memory";
    case InterruptsStatus::kSources: return "source table full";
    case InterruptsStatus::kBadRing: return "ring refused";
    case InterruptsStatus::kProtectedWrite: return "protected write refused";
    case InterruptsStatus::kBusMaster: return "bus mastering refused";
    case InterruptsStatus::kDeviceLost: return "not answering";
  }
  return "unknown";
}

InterruptsStatus AmdNavi1xInterrupts::fail(InterruptsStatus status) {
  stop();
  return status;
}

InterruptsStatus AmdNavi1xInterrupts::start(const InterruptsSetup& setup) {
  stop();
  if (setup.gc == nullptr || setup.mmio == nullptr || setup.writeback == nullptr || setup.pci == nullptr || setup.sdma_instances == 0 ||
      setup.sdma_instances > 2) [[unlikely]] {
    return InterruptsStatus::kBadSetup;
  }
  bus_address_ = ih_uses_bus_address(setup.apu, setup.psp_loads_firmware);
  if ((bus_address_ && setup.allocator == nullptr) || (!bus_address_ && setup.memory == nullptr)) [[unlikely]] {
    return InterruptsStatus::kBadSetup;
  }
  memory_ = setup.memory;
  gmc_ = setup.gmc;
  pci_ = setup.pci;
  function_ = setup.function;
  for (uint64_t& c : counts_) __atomic_store_n(&c, 0, __ATOMIC_RELAXED);

  // 14.1: the ring's memory.
  ArrayView<uint32_t> words;
  uint64_t gpu = 0;
  if (bus_address_) {
    if (!bus_ring_.allocate(*setup.allocator, kBusRingBytes, kPage)) [[unlikely]] return fail(InterruptsStatus::kNoMemory);
    words = words_of(bus_ring_.view());
    gpu = bus_ring_.bus();
  } else {
    if (!memory_->allocate(kIhRingBytes, kPage, amd_fw::Placement::Gtt, &gtt_ring_)) [[unlikely]] return fail(InterruptsStatus::kNoMemory);
    gtt_ring_.cpu.fill(0);
    words = words_of(gtt_ring_.cpu);
    gpu = gtt_ring_.gpu_address;
  }
  if (words.size() < kIhRingBytes / 4) [[unlikely]] return fail(InterruptsStatus::kNoMemory);

  const amd_core::IhRingConfig config = ih_ring_config(bus_address_, setup.doorbells != nullptr, false, false);
  amd_core::AmdCoreIhRing& ring = ring_.emplace(config, words, gpu, *setup.writeback, *setup.mmio, setup.doorbells);
  const amd_core::IhError ring_error = ring.init(kIhRingBytes);
  if (ring_error == amd_core::IhError::kNoWriteback) [[unlikely]] return fail(InterruptsStatus::kNoMemory);
  if (ring_error != amd_core::IhError::kNone) [[unlikely]] return fail(InterruptsStatus::kBadRing);

  // 14.4: the sources, sealed before the ring can deliver anything.
  table_ = amd_core::AmdCoreIrqTable();
  if (!add_core_sources(table_, &AmdNavi1xInterrupts::on_entry, this, setup.sdma_instances, false)) [[unlikely]] {
    return fail(InterruptsStatus::kSources);
  }
  if (setup.power_sources && !add_power_sources(table_, &AmdNavi1xInterrupts::on_entry, this)) [[unlikely]] {
    return fail(InterruptsStatus::kSources);
  }
  for (const uint8_t source : setup.display_sources) {
    if (!table_.add(ih_client::kDce, source, &AmdNavi1xInterrupts::on_entry, this)) [[unlikely]] return fail(InterruptsStatus::kSources);
  }
  table_.seal();

  // The thread half, then the message line: RPTR_REARM (14.2 step 4) is set only when MSI delivers the interrupt.
  // The IH object exists (disabled: pending() answers false) before the routine can be called.
  AmdNavi1xIh& ih = ih_.emplace(*setup.gc, ring);
  work_started_ = true;
  (void)work_.start("amd-navi1x-ih", &AmdNavi1xInterrupts::on_work, this);   // false: run from poll()
  lines_ = setup.lines;
  attach_message_line(setup);

  IhSetup ih_setup;
  ih_setup.dummy_page = setup.dummy_page_bus;
  ih_setup.msi = attached_;
  ih_setup.direct_firmware_load = !setup.psp_loads_firmware;
  switch (ih.init(ih_setup, *this)) {
    case IhStatus::kOk:
      return InterruptsStatus::kOk;
    case IhStatus::kBadRing:
      return fail(InterruptsStatus::kBadRing);
    case IhStatus::kProtectedWrite:
      return fail(InterruptsStatus::kProtectedWrite);
    case IhStatus::kBusMaster:
      return fail(InterruptsStatus::kBusMaster);
    case IhStatus::kDeviceLost:
      return fail(InterruptsStatus::kDeviceLost);
  }
  return fail(InterruptsStatus::kBadRing);
}

void AmdNavi1xInterrupts::stop() {
  // The ring stops writing first; then no routine or thread half may still look at it before it goes away.
  if (ih_.has_value() && ih_.value().enabled()) (void)ih_.value().disable();
  detach_message_line();
  if (work_started_) {
    work_.stop();
    work_started_ = false;
  }
  ih_.reset();
  if (bus_master_taken_ && pci_ != nullptr) {
    const uint32_t command = pci_->read32(function_, kPciCommandRegister) & 0xFFFFu;
    pci_->write32(function_, kPciCommandRegister, command & ~kPciCommandBusMaster);
  }
  bus_master_taken_ = false;
  ring_.reset();   // gives its write-back slots back
  if (gtt_ring_.valid() && memory_ != nullptr) memory_->release(gtt_ring_);
  gtt_ring_ = amd_fw::GpuBuffer{};
  bus_ring_.release();
  table_ = amd_core::AmdCoreIrqTable();
}

bool AmdNavi1xInterrupts::enable_bus_mastering() {
  // 14.2 step 9. The upper half of the command dword is the status register, whose error bits clear on a 1: write the command half only.
  const uint32_t command = pci_->read32(function_, kPciCommandRegister);
  if (command == 0xFFFFFFFFu) [[unlikely]] return false;   // the function is gone
  if ((command & kPciCommandBusMaster) != 0) return true;   // already on (the firmware left it so): not ours to give back
  pci_->write32(function_, kPciCommandRegister, (command & 0xFFFFu) | kPciCommandBusMaster);
  if ((pci_->read32(function_, kPciCommandRegister) & kPciCommandBusMaster) == 0) [[unlikely]] return false;
  bus_master_taken_ = true;
  return true;
}

void AmdNavi1xInterrupts::attach_message_line(const InterruptsSetup& setup) {
  attached_ = false;
  if (lines_ == nullptr) return;   // polled
  const uint64_t destination = setup.msi_destination.has_value() ? setup.msi_destination.value() : kernel::core_hardware_id(0);
  if (destination > kMsiMaxDestination) return;   // no x86 message destination: poll
  const Optional<driver::IInterruptLines::MessageLine> line = lines_->allocate_message_line();
  if (!line.has_value() || line.value().vector > 0xFFFF) return;   // no message lines here (AArch64, RISC-V): poll
  PciMsi& msi = msi_.emplace(*pci_);
  if (!msi.enable(function_, kMsiAddressBase | (destination << 12), static_cast<uint16_t>(line.value().vector))) {
    msi_.reset();   // no MSI capability: poll (INTx is not routed for units)
    return;
  }
  if (!lines_->attach(line.value().number, false, true, &AmdNavi1xInterrupts::on_message, this, "amd-navi1x")) {
    msi_.reset();
    return;
  }
  line_ = line.value().number;
  attached_ = true;
}

void AmdNavi1xInterrupts::detach_message_line() {
  if (attached_ && lines_ != nullptr) lines_->detach(line_, &AmdNavi1xInterrupts::on_message, this);
  attached_ = false;
  msi_.reset();
}

bool AmdNavi1xInterrupts::on_message(void* context) {
  // The message is this function's alone; the ring says whether there is work. The read pointer is moved by the thread half.
  AmdNavi1xInterrupts* self = static_cast<AmdNavi1xInterrupts*>(context);
  if (!self->ih_.has_value() || !self->ih_.value().pending()) return false;
  self->work_.signal();
  return true;
}

void AmdNavi1xInterrupts::on_work(void* context) {
  AmdNavi1xInterrupts* self = static_cast<AmdNavi1xInterrupts*>(context);
  if (self->ih_.has_value()) (void)self->ih_.value().process(self->table_);
}

uint32_t AmdNavi1xInterrupts::poll() {
  if (!ih_.has_value() || !ih_.value().enabled()) return 0;
  if (!attached_) return ih_.value().process(table_);
  return work_.pump() ? 1 : 0;
}

void AmdNavi1xInterrupts::on_entry(void* context, const amd_core::IvEntry& iv) {
  AmdNavi1xInterrupts* self = static_cast<AmdNavi1xInterrupts*>(context);
  const IhClassified event = classify_interrupt(iv);
  const uint32_t index = static_cast<uint32_t>(event.event);
  if (index < kEvents) (void)__atomic_add_fetch(&self->counts_[index], 1, __ATOMIC_RELAXED);
  if (event.event == IhEvent::kVmFault && self->gmc_ != nullptr) {
    // 9.6: read, acknowledge and decode the status; the fault stays recorded for whoever handles the faulting context.
    VmFault fault;
    if (self->gmc_->handle_fault(iv, &fault)) {
      kernel::ScopedMutex guard(self->fault_lock_);
      self->last_fault_ = fault;
    }
  }
  IAmdNavi1xInterruptSink* sink = __atomic_load_n(&self->sink_, __ATOMIC_ACQUIRE);
  if (sink != nullptr) sink->on_interrupt(event, iv);
}

uint64_t AmdNavi1xInterrupts::count(IhEvent event) const {
  const uint32_t index = static_cast<uint32_t>(event);
  return index < kEvents ? __atomic_load_n(&counts_[index], __ATOMIC_RELAXED) : 0;
}

VmFault AmdNavi1xInterrupts::last_fault() const {
  kernel::ScopedMutex guard(fault_lock_);
  return last_fault_;
}

}  // namespace hardware::amd_navi1x
