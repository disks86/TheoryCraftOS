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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTables.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

// ---------------------------------------------------------------- configuration space

uint64_t XeLpPciConfig::read(uint64_t offset, uint8_t bytes) {
  const uint64_t all = bytes >= 8 ? ~uint64_t{0} : ((uint64_t{1} << (8 * bytes)) - 1);
  if (!bus_ || (bytes != 1 && bytes != 2 && bytes != 4) || offset >= length() || (offset & (bytes - 1)) != 0) [[unlikely]] return all;
  const uint32_t dword = bus_->read32(address_, static_cast<uint16_t>(offset & ~uint64_t{3}));
  return (dword >> (8 * (offset & 3))) & all;
}

void XeLpPciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!bus_ || (bytes != 1 && bytes != 2 && bytes != 4) || offset >= length() || (offset & (bytes - 1)) != 0) [[unlikely]] return;
  const uint16_t aligned = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_->write32(address_, aligned, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = static_cast<uint32_t>(8 * (offset & 3));
  const uint32_t mask = ((1u << (8 * bytes)) - 1) << shift;
  const uint32_t old = bus_->read32(address_, aligned);
  bus_->write32(address_, aligned, (old & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask));
}

uint64_t pci_bar_length(driver::IRegisterSpace& config, uint16_t offset) {
  const uint32_t low = config.read32(offset);
  if (low == 0xFFFFFFFFu || (low & 0x7u) != 0x4u) [[unlikely]] return 0;   // bit 0 clear (memory), bits 2:1 = 2 (64-bit)
  const uint32_t high = config.read32(offset + 4u);
  const uint16_t command = config.read16(kPciCommand);
  config.write16(kPciCommand, static_cast<uint16_t>(command & ~kPciMemoryEnable));   // no decode while the BAR holds all-ones
  config.write32(offset, 0xFFFFFFFFu);
  config.write32(offset + 4u, 0xFFFFFFFFu);
  const uint64_t mask = (uint64_t{config.read32(offset + 4u)} << 32) | (config.read32(offset) & ~uint64_t{0xF});
  config.write32(offset, low);
  config.write32(offset + 4u, high);
  config.write16(kPciCommand, command);
  if (mask == 0) [[unlikely]] return 0;
  return ~mask + 1;
}

namespace {
template <uint32_t N>
struct MatchTable {
  driver::PciMatch rows[N];
};
constexpr MatchTable<tables::kDeviceCount> make_matches() {
  MatchTable<tables::kDeviceCount> t{};
  for (uint32_t i = 0; i < tables::kDeviceCount; ++i) t.rows[i] = driver::PciMatch{0x8086, tables::kDevices[i].device_id, 0xFFFF, kPciClassDisplay, 0xFF};
  return t;
}
constexpr MatchTable<tables::kDeviceCount> kMatches = make_matches();
}  // namespace

ArrayView<const driver::PciMatch> xelp_pci_matches() { return ArrayView<const driver::PciMatch>(kMatches.rows, tables::kDeviceCount); }

// ---------------------------------------------------------------- probe

const char* IntelXeLpProbe::name() const { return owner_.name(); }
const char* IntelXeLpProbe::status() const { return owner_.status(); }
bool IntelXeLpProbe::start() { return owner_.started(); }
bool IntelXeLpProbe::resume() { return owner_.started(); }
uint64_t IntelXeLpProbe::vram_bytes() const {
  if (!owner_.started()) return 0;
  const XeLpMemory& m = owner_.memory();
  return m.has_local ? m.local.allocatable_bytes() : m.stolen.stolen_bytes;
}

// ---------------------------------------------------------------- instance

const char* IntelXeLpInstance::name() const {
  if (!identity_.valid()) return "Intel Xe-LP";
  switch (identity_.subplatform) {
    case Subplatform::TigerLake: return "Intel Tiger Lake (Xe-LP)";
    case Subplatform::RocketLake: return "Intel Rocket Lake (Xe-LP)";
    case Subplatform::Dg1: return "Intel DG1 (Xe-LP)";
    case Subplatform::AlderLakeS: return "Intel Alder Lake S (Xe-LP)";
    case Subplatform::AlderLakeP: return "Intel Alder Lake P (Xe-LP)";
    case Subplatform::AlderLakeN: return "Intel Alder Lake N (Xe-LP)";
    case Subplatform::RaptorLakeS: return "Intel Raptor Lake S (Xe-LP)";
    case Subplatform::RaptorLakeU: return "Intel Raptor Lake U (Xe-LP)";
    case Subplatform::RaptorLakeP: return "Intel Raptor Lake P (Xe-LP)";
    default: return "Intel Xe-LP";
  }
}

const char* IntelXeLpInstance::failure_text(XeLpGtStep step, MemStatus status) {
  if (status == MemStatus::Dead) return step == XeLpGtStep::Pcode ? "the device does not answer (PCODE reads all-ones)" : "the device does not answer";
  if (status == MemStatus::OutOfMemory) return "out of memory";
  switch (step) {
    case XeLpGtStep::Pcode: return status == MemStatus::NotReady ? "PCODE not initialised: probe deferred" : "PCODE start-up failed";
    case XeLpGtStep::LocalMemory: return "memory layout invalid";
    case XeLpGtStep::Forcewake: return status == MemStatus::NoWake ? "forcewake timed out" : "forcewake reset failed";
    case XeLpGtStep::Fuses: return "fuses out of range";
    case XeLpGtStep::Reset: return "the GT reset failed";
    case XeLpGtStep::InterruptsOff: return "interrupts could not be disabled";
    case XeLpGtStep::Ggtt: return status == MemStatus::Invalid ? "memory layout invalid" : "the GGTT could not be set up";
    case XeLpGtStep::Pat: return "the PAT could not be programmed";
    case XeLpGtStep::GtWorkarounds: return "GT workarounds did not stick";
    case XeLpGtStep::Mocs: return "MOCS tables did not stick";
    case XeLpGtStep::AddressSpaces: return "address spaces could not be restored";
    case XeLpGtStep::Firmware: return status == MemStatus::NotReady ? "no GuC firmware: probe deferred" : "firmware load failed";
    case XeLpGtStep::Engines: return "an engine did not start";
    case XeLpGtStep::InterruptsOn: return "interrupts could not be enabled";
    case XeLpGtStep::DefaultContexts: return status == MemStatus::Timeout ? "default context hung" : "default context image invalid";
    case XeLpGtStep::Rc6: return "RC6 could not be set up";
    case XeLpGtStep::Rps: return "RPS could not be set up";
    default: return "GT bring-up failed";
  }
}

bool IntelXeLpInstance::fail(const char* status) {
  status_ = status;
  release();
  return false;
}

void IntelXeLpInstance::release() {
#if defined(INTEL_XELP_3D_DEVICE)
  device_.reset();   // gives its memory back to the queue, then the queue unmaps the rest
  queue_.reset();
  runner_.reset();
#endif
  if (gt_ && (gt_->running() || gt_->suspended())) (void)gt_->stop();
  gt_.reset();
  hardware_.reset();   // releases the wells and every GPU buffer
  if (command_changed_) {
    config_.write16(kPciCommand, saved_command_);
    command_changed_ = false;
  }
  started_ = false;
}

bool IntelXeLpInstance::start() {
  if (started_) [[unlikely]] return true;
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || !context_.is_pci()) [[unlikely]] return fail("missing services");
  config_ = XeLpPciConfig(*services.pci, context_.pci_device.address);
  // 1. Identification.
  const uint8_t revision = config_.read8(kPciRevision);
  if (!identify(context_.pci_device.vendor_id, context_.pci_device.device_id, revision, &identity_)) [[unlikely]] return fail("not an Xe-LP device");
  features_ = features_of(identity_);
  const XeLpBarLayout layout = bar_layout(features_);
  const uint64_t bar0 = services.pci->memory_bar(context_.pci_device.address, 0);
  if (bar0 == 0) [[unlikely]] return fail("no BAR 0");
  saved_command_ = config_.read16(kPciCommand);
  if (saved_command_ == 0xFFFFu) [[unlikely]] return fail("the device does not answer (configuration space)");
  // BAR 2 is sized while memory decode is still as the firmware left it (pci_bar_length turns decode off around the probe).
  const uint64_t bar2 = pci_bar_length(config_, kPciBar2);
  // Memory decode and bus mastering on (the engines read and write system memory); INTx masked while the unit polls.
  const uint16_t command = static_cast<uint16_t>(saved_command_ | kPciMemoryEnable | kPciBusMaster | kPciInterruptDisable);
  if (command != saved_command_) {
    config_.write16(kPciCommand, command);
    command_changed_ = true;
  }
  driver::IRegisterSpace* registers = driver::driver_register_space(services, bar0, layout.register_bytes, mmio_storage_);
  if (!registers) [[unlikely]] return fail("BAR 0 cannot be mapped");
  driver::IRegisterSpace* gtt = driver::driver_register_space(services, bar0 + layout.ggtt_offset, layout.ggtt_window_bytes, gtt_storage_);
  if (!gtt) [[unlikely]] return fail("the GGTT half of BAR 0 cannot be mapped");

  XeLpGtHardwareConfig hc;
  hc.identity = identity_;
  hc.registers = registers;
  hc.gtt = gtt;
  hc.config = &config_;
  hc.bar2_bytes = bar2;
  hc.time = services.time;
  hc.allocator = services.allocator;
  hc.firmware = services.firmware;   // the GuC and HuC files of section 8 (null: a GuC-submission part defers)
  hardware_ = UniquePointer<IntelXeLpGtHardware>::make(*services.allocator, hc);
  if (!hardware_) [[unlikely]] return fail("out of memory");
  if (const MemStatus st = hardware_->prepare(); st != MemStatus::Ok) [[unlikely]] return fail(failure_text(XeLpGtStep::None, st));
  gt_ = UniquePointer<IntelXeLpGt>::make(*services.allocator, *hardware_);
  if (!gt_) [[unlikely]] return fail("out of memory");
  // 7.1 steps 2 to 15.
  if (const MemStatus st = gt_->initialize(); st != MemStatus::Ok) [[unlikely]] {
    pcode_retried_ = hardware_->pcode_retried();
    return fail(failure_text(gt_->failed_step(), st));
  }
  topology_ = hardware_->topology();
  memory_ = hardware_->memory();
  pcode_retried_ = hardware_->pcode_retried();
  if (gt_->reset_at_start()) status_ = "running (reset a GT left running)";
  else status_ = identity_.stepping_beyond_table ? "running (revision above the stepping table)" : "running";
  started_ = true;
#if defined(INTEL_XELP_3D_DEVICE)
  start_3d();   // a GT without its 3D device still offers everything else
#endif
  return true;
}

#if defined(INTEL_XELP_3D_DEVICE)
void IntelXeLpInstance::start_3d() {
  allocators::IAllocator* allocator = context_.services.allocator;
  XeLpPpgtt* vm = hardware_ ? hardware_->kernel_address_space() : nullptr;
  if (!allocator || !vm || !gt_) [[unlikely]] {
    status_3d_ = "no kernel address space";
    return;
  }
  runner_ = UniquePointer<XeLpGtBatchRunner>::make(*allocator, *gt_);
  if (runner_) queue_ = UniquePointer<XeLpRenderQueue>::make(*allocator, *allocator, *vm, *runner_, identity_, features_, topology_);
  if (queue_) device_ = UniquePointer<IntelXeLpGraphicsDevice>::make(*allocator, *allocator, *queue_);
  if (!device_) [[unlikely]] {
    queue_.reset();
    runner_.reset();
    status_3d_ = "out of memory";
    return;
  }
  const MemStatus st = device_->initialize();
  if (st != MemStatus::Ok) [[unlikely]] {
    device_.reset();
    queue_.reset();
    runner_.reset();
    status_3d_ = st == MemStatus::OutOfMemory ? "out of memory" : "initialisation failed";
    return;
  }
  status_3d_ = "ready";
}

graphics::IGraphicsDevice* IntelXeLpInstance::graphics_device() {
  if (!started_ || !gt_ || !gt_->running() || !device_ || !device_->ready()) return nullptr;
  return device_.get();
}
#endif

void IntelXeLpInstance::stop() {
  if (!started_ && !hardware_ && !command_changed_) return;
  release();
  status_ = "stopped";
}

bool IntelXeLpInstance::suspend() {
  if (!started_ || !gt_) return true;
  // 15.5 suspend (not suspend-to-idle: the host's suspend powers the device down).
  const MemStatus st = gt_->suspend(false);
  if (st != MemStatus::Ok) [[unlikely]] {
    status_ = failure_text(gt_->failed_step(), st);
    return false;   // the GT is still running (a DG1 local-memory save failed)
  }
  status_ = "suspended";
  return true;
}

bool IntelXeLpInstance::resume() {
  if (!started_ || !gt_) return true;
  // The configuration space may have lost the command bits over the sleep.
  if (command_changed_) config_.write16(kPciCommand, static_cast<uint16_t>(saved_command_ | kPciMemoryEnable | kPciBusMaster | kPciInterruptDisable));
  // 15.5 resume.
  const MemStatus st = gt_->resume();
  if (st != MemStatus::Ok) [[unlikely]] {
    status_ = st == MemStatus::Dead ? "lost over the sleep" : failure_text(gt_->failed_step(), st);
    const char* text = status_;
    release();
    status_ = text;
    return false;
  }
  status_ = "running";
  return true;
}

}  // namespace hardware::intel_xelp
