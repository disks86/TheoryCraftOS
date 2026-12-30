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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Instance.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::intel_xe2 {

namespace {

constexpr uint16_t kPciBar0 = 0x10;
constexpr uint32_t kMaxDevices = 64;
#if defined(__x86_64__)
constexpr uint64_t kMsiAddressBase = 0xFEE00000;   // the x86 message address of a physical destination (bits 19:12: the APIC id)
constexpr uint64_t kMsiMaxDestination = 0xFF;
#endif

// One match per row of 1.2, built from the platform table at first use (the registry keeps the view: static storage).
struct MatchTable {
  driver::PciMatch rows[kMaxDevices];
  uint32_t count = 0;
};

const MatchTable& matches() {
  static const MatchTable table = [] {
    MatchTable t{};
    for (const Xe2PciId& id : pci_ids()) {
      if (t.count == kMaxDevices) break;
      const bool any_class = platform_properties(id.platform).match_by_id_only;
      t.rows[t.count++] = driver::PciMatch{kIntelVendor, id.device, 0xFFFF, any_class ? uint8_t{0xFF} : kPciClassDisplay,
                                           any_class ? uint8_t{0xFF} : kPciSubclassVga};
    }
    return t;
  }();
  return table;
}

const char* product_name(Xe2Platform platform) {
  switch (platform) {
    case Xe2Platform::LunarLake: return "Intel Lunar Lake graphics (Xe2)";
    case Xe2Platform::Battlemage: return "Intel Arc Battlemage (Xe2)";
    case Xe2Platform::PantherLake: return "Intel Panther Lake graphics (Xe3)";
    case Xe2Platform::WildcatLake: return "Intel Wildcat Lake graphics (Xe3)";
    case Xe2Platform::NovaLakeS: return "Intel Nova Lake S graphics (Xe3)";
    case Xe2Platform::NovaLakeP: return "Intel Nova Lake P graphics (Xe3P)";
    case Xe2Platform::CrescentIsland: return "Intel Crescent Island (Xe3P)";
    case Xe2Platform::Count: break;
  }
  return "Intel Xe2/Xe3 graphics";
}

const char* failed_text(DeviceStep step) {
  switch (step) {
    case DeviceStep::None: return "failed";
    case DeviceStep::Arguments: return "failed: missing services";
    case DeviceStep::Match: return "failed: not a device of this unit";
    case DeviceStep::Survivability: return "failed: power controller not ready";
    case DeviceStep::LocalMemory: return "failed: local memory";
    case DeviceStep::Identify: return "failed: identification (GMD_ID)";
    case DeviceStep::EarlyGt: return "failed: GT early init";
    case DeviceStep::Ggtt: return "failed: GGTT";
    case DeviceStep::Gt: return "failed: GT init";
    case DeviceStep::WrongState: return "failed: wrong state";
  }
  return "failed";
}

}  // namespace

ArrayView<const driver::PciMatch> xe2_pci_matches() {
  const MatchTable& t = matches();
  return ArrayView<const driver::PciMatch>(t.rows, t.count);
}

bool xe2_read_bar(const IPciBus& pci, PciAddress address, uint8_t index, Xe2PciBar* out) {
  if (!out || index > 5) [[unlikely]] return false;
  *out = Xe2PciBar();
  const uint16_t reg = static_cast<uint16_t>(kPciBar0 + 4u * index);
  const uint32_t low = pci.read32(address, reg);
  if ((low & 1u) != 0) [[unlikely]] return false;   // I/O
  const bool is64 = ((low >> 1) & 3u) == 2u;
  if (is64 && index == 5) [[unlikely]] return false;
  const uint32_t high = is64 ? pci.read32(address, static_cast<uint16_t>(reg + 4)) : 0;
  // Decoding off while the BAR reads back its size mask (6.2.5.1), then everything as it was.
  const uint32_t command = pci.read32(address, kPciCommand);
  pci.write32(address, kPciCommand, command & ~uint32_t{kPciCommandMemory | 1u});
  pci.write32(address, reg, 0xFFFFFFFFu);
  if (is64) pci.write32(address, static_cast<uint16_t>(reg + 4), 0xFFFFFFFFu);
  const uint32_t mask_low = pci.read32(address, reg);
  const uint32_t mask_high = is64 ? pci.read32(address, static_cast<uint16_t>(reg + 4)) : 0xFFFFFFFFu;
  pci.write32(address, reg, low);
  if (is64) pci.write32(address, static_cast<uint16_t>(reg + 4), high);
  pci.write32(address, kPciCommand, command);
  const uint64_t mask = (uint64_t{mask_high} << 32) | (mask_low & ~uint32_t{0xF});
  if ((mask & 0xFFFFFFFFu) == 0 && (!is64 || mask_high == 0)) [[unlikely]] return false;   // not implemented
  // A device that does not answer reads all-ones everywhere: that is no BAR either.
  if (low == 0xFFFFFFFFu) [[unlikely]] return false;
  out->memory = true;
  out->is64 = is64;
  out->prefetchable = (low & 8u) != 0;
  out->base = (uint64_t{high} << 32) | (low & ~uint32_t{0xF});
  out->size = ~mask + 1;
  return true;
}

// ---------------------------------------------------------------- probe

const char* IntelXe2Probe::name() const { return owner_.name(); }
const char* IntelXe2Probe::status() const { return owner_.status(); }
bool IntelXe2Probe::start() { return owner_.usable(); }
bool IntelXe2Probe::resume() { return owner_.usable(); }

uint64_t IntelXe2Probe::vram_bytes() const {
  const IntelXe2Stack* stack = owner_.stack();
  if (!stack) return 0;
  const IntelXe2Device& d = stack->device();
  return d.discrete() ? d.local_memory().usable_size : d.stolen_memory().size;
}

// ---------------------------------------------------------------- instance

bool IntelXe2Instance::usable() const {
  if (!stack_) return false;
  const DeviceState s = stack_->device().state();
  return s == DeviceState::Running || s == DeviceState::Survivability;
}

bool IntelXe2Instance::interrupt_routine(void* context) { return static_cast<IntelXe2Instance*>(context)->stack_->handle_interrupt(); }

// 4: one MSI vector to the boot core. Without interrupt lines, a message line, an MSI capability or an x86 message address the device
// is polled (IntelXe2Stack::poll and the backend's waits).
void IntelXe2Instance::attach_interrupt() {
#if defined(__x86_64__)
  driver::IInterruptLines* lines = context_.services.interrupts;
  const IPciBus* pci = context_.services.pci;
  if (!lines || !pci) return;
  const uint64_t destination = kernel::core_hardware_id(0);
  if (destination > kMsiMaxDestination) return;
  const Optional<driver::IInterruptLines::MessageLine> message = lines->allocate_message_line();
  if (!message.has_value() || message.value().vector > 0xFFFFu) return;
  msi_.emplace(*pci);
  if (!msi_->enable(context_.pci_device.address, kMsiAddressBase | (destination << 12), static_cast<uint16_t>(message.value().vector))) {
    msi_.reset();
    return;
  }
  // A message is an edge.
  if (!lines->attach(message.value().number, false, true, &IntelXe2Instance::interrupt_routine, this, "intel-xe2")) {
    msi_.reset();
    return;
  }
  line_ = message.value().number;
  line_attached_ = true;
#endif
}

void IntelXe2Instance::detach_interrupt() {
  if (line_attached_ && context_.services.interrupts) context_.services.interrupts->detach(line_, &IntelXe2Instance::interrupt_routine, this);
  line_attached_ = false;
  msi_.reset();   // MSI off, the legacy pin back
}

graphics::IGraphicsDevice* IntelXe2Instance::graphics_device() {
#if !defined(__aarch64__)
  return graphics_.device();
#else
  return nullptr;   // request R11: no floating point for IGraphicsDevice in the AArch64 kernel
#endif
}

void IntelXe2Instance::release() {
#if !defined(__aarch64__)
  graphics_.detach();   // before the stack: it uses the stack's xe backend
#endif
  graphics_status_ = Xe2RenderStatus::NotReady;
  shaders_.detach();
  detach_interrupt();
  if (stack_) stack_->stop();
  stack_.reset();
  if (command_saved_ && context_.services.pci) context_.services.pci->write32(context_.pci_device.address, kPciCommand, saved_command_);
  command_saved_ = false;
}

bool IntelXe2Instance::start() {
  if (usable()) return true;
  const driver::DriverServices& services = context_.services;
  if (!services.allocator || !services.time || !services.pci || !context_.is_pci()) [[unlikely]] {
    set_status("failed: missing services");
    return false;
  }
  const PciDeviceInfo& info = context_.pci_device;
  Xe2PciId row{};
  const PciMatch match = match_pci(info.vendor_id, info.device_id, info.class_code, info.subclass, false, &row);
  if (match != PciMatch::Match) [[unlikely]] {
    set_status(match == PciMatch::NeedsForce ? "not bound: needs a forced probe (1.2)" : "not bound: not a device of this unit");
    return false;
  }
  name_ = product_name(row.platform);
  const IPciBus& pci = *services.pci;

  // Step 3 (before decoding is switched on: sizing turns it off for a moment): BAR 0 and BAR 2.
  Xe2PciBar bar0, bar2;
  if (!xe2_read_bar(pci, info.address, 0, &bar0) || bar0.base == 0 || bar0.size < kBar0MapBytes) [[unlikely]] {
    set_status("failed: BAR 0 missing or smaller than 16 MiB");
    return false;
  }
  if (!xe2_read_bar(pci, info.address, 2, &bar2)) bar2 = Xe2PciBar();   // integrated parts without an aperture: no stolen memory

  // Step 1: memory decoding and bus mastering, the old command word kept for the way back.
  saved_command_ = static_cast<uint16_t>(pci.read32(info.address, kPciCommand));
  command_saved_ = true;
  pci.write32(info.address, kPciCommand, uint32_t{saved_command_} | kPciCommandMemory | kPciCommandBusMaster);

  driver::IRegisterSpace* bar = driver::driver_register_space(services, bar0.base, kBar0MapBytes, bar0_storage_);
  if (!bar) [[unlikely]] {
    release();
    set_status("failed: BAR 0 cannot be mapped");
    return false;
  }
  Xe2StackParts parts;
  parts.bar0 = bar;
  parts.time = services.time;
  parts.allocator = services.allocator;
  parts.firmware = services.firmware;
  parts.wedge = this;
  Xe2StackOptions options;
  stack_ = UniquePointer<IntelXe2Stack>::make(*services.allocator, parts, options);
  if (!stack_) [[unlikely]] {
    release();
    set_status("failed: out of memory");
    return false;
  }
  attach_interrupt();

  Xe2PciInfo pinfo;
  pinfo.vendor = info.vendor_id;
  pinfo.device = info.device_id;
  pinfo.class_code = info.class_code;
  pinfo.subclass = info.subclass;
  pinfo.revision = static_cast<uint8_t>(pci.read32(info.address, kPciRevision) & 0xFFu);
  pinfo.bar2_base = bar2.base;
  pinfo.bar2_size = bar2.size;
  if (!stack_->start(pinfo)) [[unlikely]] {
    const DeviceStep step = stack_->device().failed_step();
    release();
    set_status(failed_text(step));
    return false;
  }
  if (stack_->device().state() == DeviceState::Survivability) {
    set_status("survivability mode");
    return true;
  }
  // 11.6: the compiler of the generation that was read. A part without one (no render engine) runs without it.
  if (!shaders_.attach(*services.allocator, stack_->device().identity())) shaders_.detach();
#if !defined(__aarch64__)
  // 11: the 3D device over the kernel's xe backend. A part without a render engine, or a device whose queue cannot be made (the
  // backend is out of memory), runs without it; the reason is in graphics_status().
  graphics_status_ = Xe2RenderStatus::NotReady;
  if (IntelXe2XeBackend* xe = stack_->xe_backend()) {
    Xe2GraphicsOptions go;
    go.poll_backend = false;   // the stack's backend runs its own worker (Xe2StackOptions::worker)
    graphics_status_ = graphics_.attach(*services.allocator, *xe, *services.time, stack_->device().identity(), go);
  }
#endif
  set_status(line_attached_ ? "running" : "running (polled)");
  return true;
}

void IntelXe2Instance::stop() {
  if (!stack_ && !command_saved_) return;
  release();
  set_status("stopped");
}

bool IntelXe2Instance::suspend() {
  if (!stack_ || stack_->device().state() != DeviceState::Running) return true;   // survivability: nothing runs that could be saved
  const bool ok = stack_->suspend();
  if (stack_->device().state() == DeviceState::Running) [[unlikely]] {
    // Local memory could not be moved out (15.3 step 4): the device keeps running and the sleep is refused.
    set_status("running (suspend refused: local memory not evicted)");
    return false;
  }
  // A GT that did not stop cleanly is suspended all the same: everything that could be switched off is off (15.3).
  set_status(ok ? "suspended" : "suspended (with errors)");
  return true;
}

bool IntelXe2Instance::resume() {
  if (!stack_) return false;
  const DeviceState now = stack_->device().state();
  if (now != DeviceState::Suspended) return now == DeviceState::Running || now == DeviceState::Survivability;
  // The host does not say whether power was lost; the GGTT tells (IntelXe2Stack::state_lost). After a loss the device writes the GGTT
  // again from its copies (15.3 resume steps 1 to 3); a resume it refuses gives everything back and fails, and the host offers the
  // function again: the re-probe of 15.3.
  if (!stack_->resume(stack_->state_lost())) [[unlikely]] {
    const DeviceStep step = stack_->device().failed_step();
    release();
    set_status(failed_text(step));
    return false;
  }
  set_status(stack_->wedged() ? "wedged" : (line_attached_ ? "running" : "running (polled)"));
  return true;
}

void IntelXe2Instance::declare_wedged(WedgeRecovery) { set_status("wedged"); }

}  // namespace hardware::intel_xe2
