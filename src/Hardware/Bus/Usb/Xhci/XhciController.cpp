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

#include "Kernel/Delay.hpp"
#include "Kernel/Sync.hpp"
#include "Hardware/Bus/Usb/Xhci/XhciController.hpp"
#include "Hardware/Bus/Pci/FirmwareDriverDetach.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware {

using namespace xhci;

namespace {
constexpr uint32_t kPciCommand = 0x04;
constexpr uint32_t kPciMemorySpace = 1u << 1;
constexpr uint32_t kPciBusMaster = 1u << 2;

constexpr uint32_t kRingTimeoutMs = 1000;
constexpr uint32_t kMaxExtCaps = 64;

// Control-transfer defaults per port speed (PSIV): full speed starts at 64 and
// is corrected after reading the first 8 descriptor bytes.
uint16_t default_max_packet(uint32_t speed_id) {
  switch (speed_id) {
    case 2:  return 8;    // low speed
    case 1:  return 64;   // full speed
    case 3:  return 64;   // high speed
    default: return 512;  // SuperSpeed and up
  }
}

// The default speed ids (PSIV) of the USB 2.0 and 3.x protocols (xHCI 7.2.2.1.3.1); 0 for an unknown speed.
uint32_t speed_id_of(UsbSpeed speed) {
  switch (speed) {
    case UsbSpeed::Full:      return 1;
    case UsbSpeed::Low:       return 2;
    case UsbSpeed::High:      return 3;
    case UsbSpeed::Super:     return 4;
    case UsbSpeed::SuperPlus: return 5;
    default:                  return 0;
  }
}

UsbSpeed to_usb_speed(uint32_t id) {
  switch (id) {
    case 1:  return UsbSpeed::Full;
    case 2:  return UsbSpeed::Low;
    case 3:  return UsbSpeed::High;
    case 4:  return UsbSpeed::Super;
    case 5:  return UsbSpeed::SuperPlus;
    default: return UsbSpeed::Unknown;
  }
}
}  // namespace

// ---------------------------------------------------------------- helpers

void XhciController::delay_us(uint64_t us) const { hardware::delay_us(us); }

bool XhciController::wait_for(uint64_t address, uint32_t mask, uint32_t value, uint32_t timeout_ms) {
  for (uint32_t waited = 0; waited <= timeout_ms * 10; ++waited) {
    if ((read32(address) & mask) == value) return true;
    delay_us(100);
  }
  return false;
}

uint64_t XhciController::port_register(uint32_t port) const {
  return op_ + kOpPortBase + uint64_t{port} * kPortStride;
}

void XhciController::ring_doorbell(uint32_t slot, uint32_t target) {
  write32(doorbells_ + uint64_t{slot} * 4, target);
}

// ---------------------------------------------------------------- bring-up

bool XhciController::initialize() {
  const uint64_t bar = pci_.memory_bar(device_.address, 0);
  if (!bar) return false;

  // The firmware's own xHCI driver must let go before we reset the controller.
  detach_firmware_drivers(st_, device_.address);
  owns_controller_ = true;

  // Memory decoding and bus mastering (DMA) must be on. Only the low command
  // bits are written: the upper half of this dword is write-1-to-clear status.
  const uint32_t command = pci_.read32(device_.address, kPciCommand) & 0xFFFF;
  pci_.write32(device_.address, kPciCommand, command | kPciMemorySpace | kPciBusMaster);

  cap_ = bar;
  const uint32_t cap_length = *reinterpret_cast<volatile uint8_t*>(cap_ + kCapLength);
  version_ = *reinterpret_cast<volatile uint16_t*>(cap_ + kCapVersion);
  const uint32_t params1 = read32(cap_ + kCapHcsParams1);
  const uint32_t params2 = read32(cap_ + kCapHcsParams2);
  const uint32_t hcc = read32(cap_ + kCapHccParams1);
  op_ = cap_ + cap_length;
  runtime_ = cap_ + (read32(cap_ + kCapRuntimeOffset) & ~0x1Fu);
  doorbells_ = cap_ + (read32(cap_ + kCapDoorbellOffset) & ~0x3u);
  max_slots_ = params1 & 0xFF;
  ports_ = (params1 >> 24) & 0xFF;
  if (ports_ > kMaxPorts) ports_ = kMaxPorts;
  context_size_ = (hcc & kHccContextSize64) ? 64 : 32;
  scratchpad_count_ = (((params2 >> 21) & 0x1F) << 5) | ((params2 >> 27) & 0x1F);

  ac64_ = hcc & kHccAc64;
  const uint32_t psa = (hcc >> 12) & 0xF;   // MaxPSASize: 2^(MaxPSASize + 1) stream contexts at most, 0 when streams are not supported
  max_stream_array_ = psa ? 1u << (psa + 1) : 0;

  failure_ = nullptr;
  if (!take_ownership() || !reset() || !setup_memory() || !start()) {
    shutdown();
    return false;
  }
  for (uint32_t port = 0; port < ports_; ++port) {   // (a controller that switches its ports' power may have left it off)
    const uint32_t status = read32(port_register(port));
    if (!(status & kPortPower)) write32(port_register(port), (status & kPortPreserveMask) | kPortPower);
  }
  return true;
}

uint64_t XhciController::connected_ports() const {
  uint64_t connected = 0;
  for (uint32_t port = 0; port < ports_; ++port) connected |= uint64_t{(read32(port_register(port)) & kPortConnected) != 0} << port;
  return connected;
}

void XhciController::enumerate_ports() {
  kernel::ScopedMutex lock_guard(lock_);
  for (uint32_t port = 0; port < ports_; ++port) {
    // Acknowledge the connect change first: one that comes after this is a device plugged in later, which poll_hotplug() takes up.
    const uint32_t status = read32(port_register(port));
    if (status & kPortConnectChange) write32(port_register(port), (status & kPortPreserveMask) | kPortConnectChange);
    if (read32(port_register(port)) & kPortConnected && !enumerate_port(port)) pending_connect_[port] = true;   // (poll_hotplug() tries again)
  }
}

void XhciController::settle_hubs() { hubs_.settle(); }

// Hands the controller from the BIOS/SMM to the OS (USB Legacy Support).
bool XhciController::take_ownership() {
  uint32_t xecp = (read32(cap_ + kCapHccParams1) >> 16) & 0xFFFF;  // in dwords
  for (uint32_t guard = 0; xecp && guard < kMaxExtCaps; ++guard) {
    const uint64_t cap = cap_ + uint64_t{xecp} * 4;
    const uint32_t header = read32(cap);
    if ((header & 0xFF) == kExtCapLegacySupport) {
      if (header & kLegacyBiosOwned) {
        write32(cap, header | kLegacyOsOwned);
        // (a firmware that does not answer is taken at its silence, as other systems do: its claim is cleared)
        if (!wait_for(cap, kLegacyBiosOwned, 0, 1000)) write32(cap, (read32(cap) & ~kLegacyBiosOwned) | kLegacyOsOwned);
      }
      // No more system management interrupts for USB events: the enables go, the events that wait (write 1 to clear) too.
      write32(cap + 4, (read32(cap + 4) & kLegacySmiPreserve) | kLegacySmiEvents);
      return true;
    }
    const uint32_t next = (header >> 8) & 0xFF;
    if (!next) break;
    xecp += next;
  }
  return true;  // no legacy-support capability: nothing to hand over
}

bool XhciController::reset() {
  // Stop first (a controller left running cannot be reset), then reset.
  write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) & ~kCmdRun);
  if (!wait_for(op_ + kOpUsbSts, kStsHalted, kStsHalted, 1000)) return fail("it does not halt");
  write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) | kCmdReset);
  delay_us(1000);   // (some controllers hang when a register is read right after the reset)
  if (!wait_for(op_ + kOpUsbCmd, kCmdReset, 0, 10000)) return fail("its reset does not end");
  return wait_for(op_ + kOpUsbSts, kStsNotReady, 0, 10000) || fail("it is not ready after the reset");
}

// Controllers without 64-bit addressing can only reach the first 4 GiB.
bool XhciController::dma_reachable(const void* p) const {
  return ac64_ || reinterpret_cast<uint64_t>(p) + 0x10000 <= 0x100000000ull;
}

bool XhciController::setup_memory() {
  if (!(read32(op_ + kOpPageSize) & 1u)) return fail("it has no 4 KiB pages");
  write32(op_ + kOpConfig, max_slots_);  // enable every slot the controller has

  dcbaa_ = static_cast<uint64_t*>(allocator_.allocate_dma((max_slots_ + 1) * 8, 4096));
  buffer_ = allocate_dma_view<uint8_t>(allocator_, 4096, 4096);
  if (!dcbaa_ || buffer_.empty() || !dma_reachable(dcbaa_)) return fail("no memory it can reach");
  __builtin_memset(dcbaa_, 0, (max_slots_ + 1) * 8);

  if (scratchpad_count_) {  // the controller keeps private state in these pages
    // (up to 1023 pages, so their table can take two pages of its own)
    scratchpad_table_ = allocate_dma_view<uint64_t>(allocator_, scratchpad_count_, 4096);
    if (scratchpad_table_.empty()) return fail("no memory for its scratchpad");
    scratchpad_table_.fill(0);
    for (uint64_t& entry : scratchpad_table_) {
      ByteView page = allocate_dma_view<uint8_t>(allocator_, 4096, 4096);
      if (page.empty()) return fail("no memory for its scratchpad");
      page.fill(0);
      entry = reinterpret_cast<uint64_t>(page.data());
    }
    dcbaa_[0] = reinterpret_cast<uint64_t>(scratchpad_table_.data());
  }
  write64(op_ + kOpDcbaap, reinterpret_cast<uint64_t>(dcbaa_));

  if (!command_ring_.init(allocator_)) [[unlikely]] return fail("no memory for its rings");
  write64(op_ + kOpCrcr, command_ring_.address() | command_ring_.cycle());  // RCS = 1

  if (!event_ring_.init(allocator_)) [[unlikely]] return fail("no memory for its rings");
  const uint64_t interrupter = runtime_ + kRtInterrupter0;
  write32(interrupter + kIrErstSize, 1);
  write64(interrupter + kIrDequeue, event_ring_.dequeue_address());
  write64(interrupter + kIrErstBase, event_ring_.segment_table_address());  // enables the ring
  return true;
}

bool XhciController::start() {
  write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) | kCmdRun);
  if (!wait_for(op_ + kOpUsbSts, kStsHalted, 0, 1000)) return fail("it does not start");
  running_ = true;

  // Prove the command and event rings work before trusting them.
  Trb completion;
  if (run_command(0, kTrbNoop << 10, &completion)) return true;
  return fail(read32(op_ + kOpUsbSts) & kStsHostError ? "it cannot reach memory (host system error)" : "no answer to its first command");
}

void XhciController::shutdown() {
  for (uint32_t i = kMaxHandles; i-- > 0;) release_device(devices_[i]);   // (devices behind hubs before the hubs)
  hubs_.clear();
  if (cap_ && running_) {
    write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) & ~kCmdRun);
    wait_for(op_ + kOpUsbSts, kStsHalted, kStsHalted, 1000);
  }
  running_ = false;
  command_ring_.release(allocator_);
  event_ring_.release(allocator_);
  for (uint64_t page : scratchpad_table_) allocator_.deallocate(reinterpret_cast<uint8_t*>(page));   // (the addresses setup_memory() wrote there, or 0)
  release_view(allocator_, scratchpad_table_);
  allocator_.deallocate(dcbaa_);
  release_view(allocator_, buffer_);
  dcbaa_ = nullptr;

  // Give the controller back: reset it (it still points at the memory we just
  // freed) and let the firmware's USB stack bind to it again.
  if (owns_controller_) {
    owns_controller_ = false;
    if (reset()) reattach_firmware_drivers(st_, device_.address);
  }
}

// ---------------------------------------------------------------- events

bool XhciController::wait_event(uint32_t type, uint64_t pointer, Trb* out, uint32_t timeout_ms) {
  return wait_event(type, ArrayView<const uint64_t>(&pointer, 1), out, timeout_ms);
}

bool XhciController::wait_event(uint32_t type, ArrayView<const uint64_t> pointers, Trb* out, uint32_t timeout_ms) {
  const uint64_t interrupter = runtime_ + kRtInterrupter0;
  for (uint32_t waited = 0; waited <= timeout_ms * 10; ++waited) {
    Trb event;
    while (event_ring_.pop(&event)) {
      // Tell the controller how far we have read (and clear the busy flag).
      write64(interrupter + kIrDequeue, event_ring_.dequeue_address() | kIrDequeueBusy);
      if (trb_type(event.control) == type) {
        for (uint64_t pointer : pointers) {
          if (event.parameter != pointer || !pointer) continue;
          *out = event;
          return true;
        }
      }
      handle_event(event);  // interrupt-endpoint data that arrived while we waited
    }
    delay_us(100);
  }
  return false;
}

bool XhciController::run_command(uint64_t parameter, uint32_t control, Trb* completion) {
  const uint64_t trb = command_ring_.push(parameter, 0, control);
  ring_doorbell(0, 0);  // doorbell 0 = command ring
  if (!wait_event(kTrbCommandCompletion, trb, completion, kRingTimeoutMs)) return false;
  return completion_code(completion->status) == kCompletionSuccess;
}

// ---------------------------------------------------------------- ports

bool XhciController::port_info(uint32_t port, UsbPortInfo* out) const {
  if (!handle_valid(port) || !out) return false;
  if (port >= ports_) {   // a device behind a hub: as it was enumerated
    kernel::ScopedMutex lock_guard(lock_);
    out->connected = devices_[port].present;
    out->speed = devices_[port].present ? to_usb_speed(devices_[port].speed_id) : UsbSpeed::Unknown;
    return true;
  }
  const uint32_t status = read32(port_register(port));
  out->connected = status & kPortConnected;
  out->speed = to_usb_speed(port_speed_id(status));
  return true;
}

bool XhciController::device_descriptor(uint32_t port, UsbDeviceDescriptor* out) const {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !out || !devices_[port].present) return false;
  *out = devices_[port].descriptor;
  return true;
}

bool XhciController::reset_port(uint32_t port) {
  const uint64_t reg = port_register(port);
  const uint32_t status = read32(reg);
  // A SuperSpeed port trains its link on its own and is already enabled.
  if (port_speed_id(status) >= 4 && (status & kPortEnabled)) return true;

  write32(reg, (status & kPortPreserveMask) | kPortReset);
  if (!wait_for(reg, kPortResetChange, kPortResetChange, 500)) return false;
  write32(reg, (read32(reg) & kPortPreserveMask) | kPortResetChange);  // acknowledge
  delay_us(10000);  // reset recovery time
  return read32(reg) & kPortEnabled;
}

uint32_t XhciController::port_generation(uint32_t port) const {
  return handle_valid(port) ? __atomic_load_n(&generation_[port], __ATOMIC_ACQUIRE) : 0;
}

bool XhciController::poll_hotplug(UsbHotplugEvent* event) {
  {
    kernel::ScopedMutex lock_guard(lock_);
    if (!running_ || !event || ports_ == 0) return false;
    if (poll_root_ports(event)) return true;
  }
  return hubs_.poll(event);   // (outside the lock: the hub driver's requests take it themselves)
}

bool XhciController::poll_root_ports(UsbHotplugEvent* event) {
  pump_events();
  for (uint32_t n = 0; n < ports_; ++n) {
    const uint32_t port = (hotplug_cursor_ + n) % ports_;
    const uint64_t reg = port_register(port);
    const uint32_t status = read32(reg);
    const bool changed = status & kPortConnectChange;
    if (changed) write32(reg, (status & kPortPreserveMask) | kPortConnectChange);   // acknowledge
    const bool connected = status & kPortConnected;
    Device& d = devices_[port];
    if (d.present && (!connected || changed)) {   // unplugged (possibly plugged in again before this look: the new device comes next)
      release_device(d);
      attempts_[port] = 0;
      pending_connect_[port] = connected;
      hotplug_cursor_ = port;
      *event = UsbHotplugEvent{0, port, false};
      return true;
    }
    if (!connected) {
      pending_connect_[port] = false;
      attempts_[port] = 0;
      continue;
    }
    if (!d.present && (changed || pending_connect_[port])) {
      pending_connect_[port] = false;
      if (enumerate_port(port)) {
        attempts_[port] = 0;
        hotplug_cursor_ = (port + 1) % ports_;
        *event = UsbHotplugEvent{0, port, true};
        return true;
      }
      if (++attempts_[port] < 3) pending_connect_[port] = true;   // devices often need a second try
    }
  }
  return false;
}

// ---------------------------------------------------------------- devices

void XhciController::release_device(Device& d) {
  if (d.present) __atomic_add_fetch(&generation_[&d - devices_], 1, __ATOMIC_ACQ_REL);
  if (d.slot) {
    Trb completion;
    run_command(0, (kTrbDisableSlot << 10) | (uint32_t{d.slot} << 24), &completion);
    dcbaa_[d.slot] = 0;
  }
  for (InterruptEndpoint& e : d.endpoints) {
    e.ring.release(allocator_);
    release_view(allocator_, e.buffer);
    e = InterruptEndpoint{};
  }
  for (BulkEndpoint& e : d.bulk) release_bulk(e);
  for (PendingBulk& p : pending_)   // what was in flight to it ends, failed
    if (p.used && !p.done && p.slot == d.slot) p.done = true, p.ok = false;
  for (UniquePointer<IsoEndpoint>& e : d.iso)
    if (e) release_iso(d, *e);
  release_view(allocator_, d.output_context);
  release_view(allocator_, d.input_context);
  d.control_ring.release(allocator_);
  d.present = false;
  d.slot = 0;
  d.configuration = 0;
  d.context_entries = 1;
  d.config_length = 0;
}

bool XhciController::enumerate_port(uint32_t port) {
  Device& d = devices_[port];
  if (!reset_port(port)) [[unlikely]] return false;
  d.speed_id = port_speed_id(read32(port_register(port)));
  d.root_port = port;
  if (!address_device(port, d)) {
    release_device(d);
    return false;
  }
  return read_descriptors(port, d);
}

// After the device was addressed: its real EP0 packet size, its device descriptor and first configuration. Releases it on failure.
bool XhciController::read_descriptors(uint32_t port, Device& d) {
  // The first 8 bytes of the device descriptor tell the real EP0 packet size.
  if (!transfer(d, 0x80, 6, 0x0100, 0, 8, true)) [[unlikely]] {
    release_device(d);
    return false;
  }
  const uint8_t reported = buffer_[7];
  const uint16_t max_packet = d.speed_id >= 4 ? (1u << reported) : reported;
  if (max_packet && max_packet != d.max_packet0 && !update_max_packet(d, max_packet)) {
    release_device(d);
    return false;
  }

  if (!transfer(d, 0x80, 6, 0x0100, 0, sizeof(UsbDeviceDescriptor), true)) [[unlikely]] {
    release_device(d);
    return false;
  }
  bytes_of(d.descriptor).copy_from(buffer_.first(sizeof(UsbDeviceDescriptor)));
  d.present = true;
  __atomic_add_fetch(&generation_[port], 1, __ATOMIC_ACQ_REL);

  // Cache the first configuration (interfaces/endpoints) for class drivers. A
  // device without a readable one is still enumerated, just not usable by them.
  if (transfer(d, 0x80, 6, 0x0200, 0, 9, true)) {
    uint16_t total = buffer_[2] | (buffer_[3] << 8);
    if (total >= 9 && total <= sizeof(d.config) && transfer(d, 0x80, 6, 0x0200, 0, total, true)) {
      ByteView(d.config).copy_from(buffer_.first(total));
      d.config_length = total;
    }
  }
  return true;
}

bool XhciController::address_device(uint32_t port, Device& d, const UsbDeviceLocation* location) {
  Trb completion;
  if (!run_command(0, kTrbEnableSlot << 10, &completion)) return false;
  d.slot = completion.control >> 24;
  if (!d.slot || d.slot > max_slots_) {
    d.slot = 0;
    return false;
  }

  const uint32_t context_bytes = 33 * context_size_;  // input control + slot + 31 endpoints
  d.output_context = allocate_dma_view<uint8_t>(allocator_, context_bytes, 4096);
  d.input_context = allocate_dma_view<uint8_t>(allocator_, context_bytes, 4096);
  if (d.output_context.empty() || d.input_context.empty() || !d.control_ring.init(allocator_) ||
      !dma_reachable(d.output_context.data()) || !dma_reachable(d.input_context.data()))
    return false;
  d.output_context.fill(0);
  d.input_context.fill(0);
  dcbaa_[d.slot] = reinterpret_cast<uint64_t>(d.output_context.data());

  d.max_packet0 = default_max_packet(d.speed_id);
  const ArrayView<uint32_t> control = context_at(d.input_context, 0);
  control[1] = (1u << 0) | (1u << 1);  // add flags: slot context and EP0
  const ArrayView<uint32_t> slot = context_at(d.input_context, 1);
  slot[0] = (d.speed_id << 20) | (1u << 27);  // one context entry (EP0)
  slot[1] = (d.root_port + 1) << 16;          // root hub port numbers start at 1
  if (location) {
    // Behind hubs: the route string names the hub port at each tier; a low- or full-speed device behind a high-speed hub also names the
    // hub (by its slot) and port whose transaction translator it is reached through (xHCI 6.2.2, 4.3.3).
    slot[0] |= location->route & 0xFFFFFu;
    if (location->translated) {
      const Device& tt = devices_[location->tt_hub];
      if (!tt.present || !tt.slot) [[unlikely]] return false;
      slot[0] |= uint32_t{location->tt_multi} << 25;
      slot[2] = uint32_t{tt.slot} | (uint32_t{location->tt_port} << 8);
    }
  }
  (void)port;
  const ArrayView<uint32_t> ep0 = context_at(d.input_context, 2);
  ep0[1] = (3u << 1) | (4u << 3) | (uint32_t{d.max_packet0} << 16);  // CErr 3, control endpoint
  const uint64_t ring = d.control_ring.address() | d.control_ring.cycle();  // DCS
  ep0[2] = static_cast<uint32_t>(ring);
  ep0[3] = static_cast<uint32_t>(ring >> 32);
  ep0[4] = 8;  // average TRB length

  return run_command(reinterpret_cast<uint64_t>(d.input_context.data()),
                     (kTrbAddressDevice << 10) | (uint32_t{d.slot} << 24), &completion);
}

// ------------------------------------------------------------ hubs

bool XhciController::enumerate_child(uint32_t handle, const UsbDeviceLocation& location) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!running_ || !hubs_.is_child_handle(handle) || location.root_port >= ports_ || !handle_valid(location.parent)) [[unlikely]]
    return false;
  if (location.translated && !handle_valid(location.tt_hub)) [[unlikely]] return false;
  Device& d = devices_[handle];
  release_device(d);   // (a free handle holds nothing; this only makes sure)
  d.speed_id = speed_id_of(location.speed);
  if (d.speed_id == 0) [[unlikely]] return false;
  d.root_port = location.root_port;
  if (!address_device(handle, d, &location)) [[unlikely]] {
    release_device(d);
    return false;
  }
  return read_descriptors(handle, d);
}

void XhciController::release_child(uint32_t handle) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!hubs_.is_child_handle(handle)) [[unlikely]] return;
  release_device(devices_[handle]);
}

// Tells the controller the device is a hub: the slot context's Hub flag, its number of ports, and for a high-speed hub its translator's
// think time and whether it has one per port (xHCI 6.2.2). Configure Endpoint takes these fields; a 0.95 controller reads them from an
// Evaluate Context command instead (4.6.7).
bool XhciController::configure_hub(uint32_t handle, const UsbHubSetup& setup) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(handle) || !devices_[handle].present) [[unlikely]] return false;
  Device& d = devices_[handle];
  d.input_context.fill(0);
  const ArrayView<uint32_t> control = context_at(d.input_context, 0);
  control[1] = 1u << 0;   // the slot context only
  const ArrayView<uint32_t> slot = context_at(d.input_context, 1);
  slot.copy_from(context_at(d.output_context, 0).first(8));
  slot[0] = (slot[0] & ~(1u << 25)) | (1u << 26) | (uint32_t{setup.multi_tt && d.speed_id == 3} << 25);
  slot[1] = (slot[1] & 0x00FFFFFFu) | (uint32_t{setup.ports} << 24);
  if (d.speed_id == 3) slot[2] = (slot[2] & ~(3u << 16)) | (uint32_t{setup.think_time & 3u} << 16);
  const uint32_t command = version_ < 0x0100 ? kTrbEvaluateContext : kTrbConfigureEndpoint;
  Trb completion;
  return run_command(reinterpret_cast<uint64_t>(d.input_context.data()), (command << 10) | (uint32_t{d.slot} << 24), &completion);
}

bool XhciController::update_max_packet(Device& d, uint16_t max_packet) {
  const ArrayView<uint32_t> control = context_at(d.input_context, 0);
  control[0] = 0;
  control[1] = 1u << 1;  // evaluate EP0 only
  const ArrayView<uint32_t> ep0 = context_at(d.input_context, 2);
  ep0[1] = (ep0[1] & 0xFFFF) | (uint32_t{max_packet} << 16);
  Trb completion;
  if (!run_command(reinterpret_cast<uint64_t>(d.input_context.data()),
                   (kTrbEvaluateContext << 10) | (uint32_t{d.slot} << 24), &completion))
    return false;
  d.max_packet0 = max_packet;
  return true;
}

// Control transfer on endpoint 0. With data_in the data lands in buffer_;
// otherwise there is no data stage. (`length` is the wLength field.)
bool XhciController::transfer(Device& d, uint8_t request_type, uint8_t request, uint16_t value,
                              uint16_t index, uint16_t length, bool data_in, const uint8_t* out_data) {
  if (data_in) buffer_.first(length).fill(0);
  if (!data_in && length && out_data) buffer_.first(length).copy_from(ConstByteView(out_data, length));
  const uint64_t setup = uint64_t{request_type} | (uint64_t{request} << 8) | (uint64_t{value} << 16) |
                         (uint64_t{index} << 32) | (uint64_t{length} << 48);
  constexpr uint32_t kTransferTypeIn = 3u << 16, kTransferTypeOut = 2u << 16;  // setup TRB TRT field; 0 = no data stage
  const bool data_out = !data_in && length > 0;

  const uint64_t setup_trb = d.control_ring.push(setup, 8,
                      (kTrbSetupStage << 10) | kTrbImmediateData | (data_in ? kTransferTypeIn : data_out ? kTransferTypeOut : 0));
  uint64_t data_trb = 0;
  if (data_in || data_out)
    data_trb = d.control_ring.push(reinterpret_cast<uint64_t>(buffer_.data()), length,
                        (kTrbDataStage << 10) | (data_in ? kTrbDirectionIn : 0));
  // The status stage runs opposite to the data: host-to-device after an IN data
  // stage, device-to-host when there was no data stage.
  const uint64_t status_trb = d.control_ring.push(
      0, 0, (kTrbStatusStage << 10) | kTrbIoc | (data_in ? 0 : kTrbDirectionIn));
  ring_doorbell(d.slot, 1);  // endpoint context index 1 = EP0

  // The status stage reports success. A device that refuses the request (STALL, part of normal operation) or does not answer ends it at the stage it was at,
  // whose event is the only one to come; the endpoint is halted then and takes no further request before it was restarted.
  const uint64_t stages[3] = {setup_trb, data_trb, status_trb};
  Trb event;
  if (wait_event(kTrbTransferEvent, ArrayView<const uint64_t>(stages), &event, kRingTimeoutMs)) {
    const uint32_t code = completion_code(event.status);
    if (code == kCompletionSuccess || code == kCompletionShortPacket)
      if (event.parameter == status_trb || wait_event(kTrbTransferEvent, status_trb, &event, kRingTimeoutMs)) {
        const uint32_t last = completion_code(event.status);
        if (last == kCompletionSuccess || last == kCompletionShortPacket) return true;
      }
  }
  (void)restart_endpoint(d, 1, d.control_ring);
  return false;
}

// ---------------------------------------------------------- class driver API

bool XhciController::configuration_descriptor(uint32_t port, ByteView buffer, uint16_t* length) const {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || !devices_[port].config_length || buffer.empty()) return false;
  const Device& d = devices_[port];
  buffer.copy_from(ConstByteView(d.config).first(d.config_length).at_most(buffer.size()));  // as much as fits
  if (length) *length = d.config_length;
  return true;
}

bool XhciController::set_configuration(uint32_t port, uint8_t configuration) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  Device& d = devices_[port];
  if (d.configuration == configuration) return true;
  if (!transfer(d, 0x00, 9, configuration, 0, 0, false)) [[unlikely]] return false;
  d.configuration = configuration;
  return true;
}

bool XhciController::control_out(uint32_t port, uint8_t request_type, uint8_t request,
                                 uint16_t value, uint16_t index) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  return transfer(devices_[port], request_type, request, value, index, 0, false);
}

bool XhciController::control_out_data(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index, ConstByteView data) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || data.size() > 4096) return false;
  return transfer(devices_[port], request_type, request, value, index, static_cast<uint16_t>(data.size()), false, data.data());
}

bool XhciController::control_in(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value,
                                uint16_t index, ByteView buffer) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || buffer.empty() || buffer.size() > 4096) return false;
  if (!transfer(devices_[port], request_type, request, value, index, static_cast<uint16_t>(buffer.size()), true)) [[unlikely]]
    return false;
  buffer.copy_from(buffer_.first(buffer.size()));
  return true;
}

void XhciController::arm_endpoint(Device& d, InterruptEndpoint& e) {
  e.ready = false;
  e.pending_trb = e.ring.push(reinterpret_cast<uint64_t>(e.buffer.data()), e.max_packet,
                              (kTrbNormal << 10) | kTrbIoc | kTrbInterruptOnShortPacket);
  ring_doorbell(d.slot, e.context_id);
}

bool XhciController::start_interrupt_in(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval) {
  return start_in_endpoint(port, endpoint_address, max_packet, interval, false);
}

// A bulk IN endpoint kept armed like an interrupt one (the packets are read with poll_interrupt_in()).
bool XhciController::start_bulk_in_stream(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) {
  return start_in_endpoint(port, endpoint_address, max_packet, 0, true);
}

// xHCI interval is 2^n * 125 us. Full/low speed bInterval counts 1 ms frames;
// high/super speed bInterval is already an exponent plus one.
uint32_t XhciController::interval_exponent(const Device& d, uint8_t interval) {
  uint32_t n;
  if (d.speed_id <= 2) {
    n = 3;
    while (n < 10 && (1u << (n - 3)) < interval) ++n;
  } else {
    n = interval ? interval - 1 : 0;
    if (n > 15) n = 15;
  }
  return n;
}

bool XhciController::start_in_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval, bool bulk) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || !(endpoint_address & 0x80)) return false;
  Device& d = devices_[port];
  InterruptEndpoint* e = nullptr;
  for (InterruptEndpoint& candidate : d.endpoints) {
    if (candidate.active && candidate.address == endpoint_address) return true;  // already running
    if (!candidate.active && !e) e = &candidate;
  }
  if (!e) return false;

  const uint8_t dci = (endpoint_address & 0x0F) * 2 + 1;  // IN endpoints are odd
  e->address = endpoint_address;
  e->context_id = dci;
  e->max_packet = max_packet;
  e->buffer = allocate_dma_view<uint8_t>(allocator_, max_packet < 64 ? 64 : max_packet, 64);
  if (e->buffer.empty() || !e->ring.init(allocator_) || !dma_reachable(e->buffer.data())) {
    e->ring.release(allocator_);
    release_view(allocator_, e->buffer);
    return false;
  }

  // Configure Endpoint: the input slot context starts as a copy of the live one.
  const uint32_t context_bytes = 33 * context_size_;
  d.input_context.fill(0);
  if (dci > d.context_entries) d.context_entries = dci;
  const ArrayView<uint32_t> control = context_at(d.input_context, 0);
  control[1] = (1u << 0) | (1u << dci);  // add: slot context and this endpoint
  const ArrayView<uint32_t> slot = context_at(d.input_context, 1);
  slot.copy_from(context_at(d.output_context, 0).first(8));
  slot[0] = (slot[0] & ~(0x1Fu << 27)) | (uint32_t{d.context_entries} << 27);

  const uint32_t n = interval_exponent(d, interval);
  const ArrayView<uint32_t> ep = context_at(d.input_context, dci + 1);
  ep[0] = bulk ? 0 : n << 16;
  ep[1] = (3u << 1) | ((bulk ? 6u : 7u) << 3) | (uint32_t{max_packet} << 16);  // CErr 3, bulk IN or interrupt IN
  const uint64_t ring = e->ring.address() | e->ring.cycle();
  ep[2] = static_cast<uint32_t>(ring);
  ep[3] = static_cast<uint32_t>(ring >> 32);
  ep[4] = bulk ? 4096u : (uint32_t{max_packet} << 16) | max_packet;  // (interrupt:) max ESIT payload, average TRB length

  Trb completion;
  if (!run_command(reinterpret_cast<uint64_t>(d.input_context.data()),
                   (kTrbConfigureEndpoint << 10) | (uint32_t{d.slot} << 24), &completion)) {
    e->ring.release(allocator_);
    release_view(allocator_, e->buffer);
    return false;
  }
  e->active = true;
  arm_endpoint(d, *e);
  return true;
}

void XhciController::handle_event(const Trb& event) {
  if (trb_type(event.control) != kTrbTransferEvent) return;  // port changes etc.: ports are polled
  const uint32_t slot = event.control >> 24;
  const uint32_t endpoint_id = (event.control >> 16) & 0x1F;
  for (PendingBulk& p : pending_) {   // an asynchronous bulk transfer (submit_bulk)
    if (!p.used || p.done || p.slot != slot || p.context_id != endpoint_id || p.trb != event.parameter) continue;
    const uint32_t code = completion_code(event.status);
    const uint32_t residual = event.status & 0xFFFFFF;
    p.ok = code == kCompletionSuccess || code == kCompletionShortPacket;
    p.transferred = residual <= p.length ? p.length - residual : 0;
    p.done = true;
    return;
  }
  for (Device& d : devices_) {
    if (!d.slot || d.slot != slot) continue;
    for (UniquePointer<IsoEndpoint>& iso : d.iso)
      if (iso && iso->context_id == endpoint_id) {
        handle_iso_event(*iso, event);
        return;
      }
    for (InterruptEndpoint& e : d.endpoints) {
      if (!e.active || e.context_id != endpoint_id || e.pending_trb != event.parameter) continue;
      const uint32_t code = completion_code(event.status);
      if (code == kCompletionSuccess || code == kCompletionShortPacket) {
        const uint32_t residual = event.status & 0xFFFFFF;
        e.received = residual < e.max_packet ? e.max_packet - residual : 0;
        e.ready = true;
      }
      return;
    }
  }
}

void XhciController::pump_events() {
  const uint64_t interrupter = runtime_ + kRtInterrupter0;
  Trb event;
  bool any = false;
  while (event_ring_.pop(&event)) {
    handle_event(event);
    any = true;
  }
  if (any) write64(interrupter + kIrDequeue, event_ring_.dequeue_address() | kIrDequeueBusy);
}

bool XhciController::poll_interrupt_in(uint32_t port, uint8_t endpoint_address, ByteView buffer, uint16_t* length) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  Device& d = devices_[port];
  pump_events();
  for (InterruptEndpoint& e : d.endpoints) {
    if (!e.active || e.address != endpoint_address) continue;
    if (!e.ready) return false;
    buffer.copy_from(ConstByteView(e.buffer).first(e.received).at_most(buffer.size()));  // as much as fits
    if (length) *length = e.received;
    arm_endpoint(d, e);
    return true;
  }
  return false;
}

// ------------------------------------------------------------ bulk endpoints

bool XhciController::start_bulk_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) {
  return start_bulk(port, endpoint_address, max_packet, 0);
}

// An interrupt OUT endpoint shares the bulk endpoints' slots and their synchronous transfer (bulk_transfer); only its context differs
// (endpoint type 3 with a service interval), and it keeps a DMA buffer of its own that interrupt_out() copies the packet into.
bool XhciController::start_interrupt_out(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval) {
  if (endpoint_address & 0x80) return false;
  return start_bulk(port, endpoint_address, max_packet, 0, interval);
}

bool XhciController::interrupt_out(uint32_t port, uint8_t endpoint_address, ConstByteView data) {
  ByteView staging;
  {
    kernel::ScopedMutex lock_guard(lock_);
    if (!handle_valid(port) || !devices_[port].present) return false;
    for (BulkEndpoint& e : devices_[port].bulk) {
      if (!e.active || e.address != endpoint_address || e.out_buffer.empty()) continue;
      if (data.size() > e.out_buffer.size()) [[unlikely]] return false;
      staging = e.out_buffer.first(data.size());
      staging.copy_from(data);
      break;
    }
  }
  if (staging.empty() && data.size() != 0) return false;
  // (One driver owns the endpoint and sends from one thread, so the staging buffer is not written again before the transfer ends.)
  uint32_t sent = 0;
  return bulk_transfer(port, endpoint_address, staging, &sent) && sent == data.size();
}

uint32_t XhciController::max_bulk_streams(uint32_t port) const {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || devices_[port].speed_id < 4 || max_stream_array_ < 2) return 0;   // (SuperSpeed and above only)
  const uint32_t controller = max_stream_array_ - 1;
  return controller < BulkEndpoint::kMaxStreams ? controller : BulkEndpoint::kMaxStreams;
}

bool XhciController::start_bulk_endpoint_streams(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint32_t streams) {
  if (streams == 0 || streams > max_bulk_streams(port)) return false;
  return start_bulk(port, endpoint_address, max_packet, streams);
}

void XhciController::release_bulk(BulkEndpoint& e) {
  e.ring.release(allocator_);
  release_view(allocator_, e.out_buffer);
  for (xhci::ProducerRing& r : e.stream_rings) r.release(allocator_);
  release_view(allocator_, e.stream_contexts);
  e = BulkEndpoint{};
}

// Configure Endpoint for a bulk endpoint; with streams its dequeue pointer is a linear primary stream array (2^(MaxPStreams + 1) entries)
// whose entries 1..streams point at a transfer ring each (SCT 1: a primary transfer ring).
bool XhciController::start_bulk(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint32_t streams, int32_t interrupt_interval) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || !max_packet || streams > BulkEndpoint::kMaxStreams) return false;
  Device& d = devices_[port];
  BulkEndpoint* e = nullptr;
  for (BulkEndpoint& candidate : d.bulk) {
    if (candidate.active && candidate.address == endpoint_address) return candidate.streams == streams;  // already running (as asked?)
    if (!candidate.active && !e) e = &candidate;
  }
  if (!e) return false;
  uint32_t max_pstreams = 0, entries = 0;
  if (streams) {
    while ((2u << max_pstreams) < streams + 1) ++max_pstreams;   // entries = 2^(MaxPStreams + 1) > the highest stream id
    entries = 2u << max_pstreams;
    if (entries > max_stream_array_) [[unlikely]] return false;
    e->stream_contexts = allocate_dma_view<uint8_t>(allocator_, uint64_t{entries} * 16, 64);
    if (e->stream_contexts.empty() || !dma_reachable(e->stream_contexts.data())) {
      release_bulk(*e);
      return false;
    }
    e->stream_contexts.fill(0);
    for (uint32_t s = 1; s <= streams; ++s) {
      xhci::ProducerRing& ring = e->stream_rings[s - 1];
      if (!ring.init(allocator_)) [[unlikely]] {
        release_bulk(*e);
        return false;
      }
      ByteWriter context(e->stream_contexts.subview(uint64_t{s} * 16, 16));
      context.le64(ring.address() | ring.cycle() | (1u << 1));   // DCS, SCT = 1
      context.le64(0);
    }
    e->streams = streams;
  } else if (!e->ring.init(allocator_)) [[unlikely]] {
    return false;
  }
  const bool interrupt = interrupt_interval >= 0;
  if (interrupt && streams) {
    release_bulk(*e);
    return false;
  }
  if (interrupt) {
    e->out_buffer = allocate_dma_view<uint8_t>(allocator_, max_packet < 64 ? 64 : max_packet, 64);
    if (e->out_buffer.empty() || !dma_reachable(e->out_buffer.data())) {
      release_bulk(*e);
      return false;
    }
  }

  const bool in = endpoint_address & 0x80;
  const uint8_t dci = (endpoint_address & 0x0F) * 2 + (in ? 1 : 0);
  e->address = endpoint_address;
  e->context_id = dci;

  d.input_context.fill(0);
  if (dci > d.context_entries) d.context_entries = dci;
  const ArrayView<uint32_t> control = context_at(d.input_context, 0);
  control[1] = (1u << 0) | (1u << dci);  // add: slot context and this endpoint
  const ArrayView<uint32_t> slot = context_at(d.input_context, 1);
  slot.copy_from(context_at(d.output_context, 0).first(8));
  slot[0] = (slot[0] & ~(0x1Fu << 27)) | (uint32_t{d.context_entries} << 27);

  constexpr uint32_t kEndpointTypeBulkOut = 2, kEndpointTypeInterruptOut = 3, kEndpointTypeBulkIn = 6;
  const ArrayView<uint32_t> ep = context_at(d.input_context, dci + 1);
  ep[0] = streams ? (max_pstreams << 10) | (1u << 15) : 0;   // MaxPStreams, LSA (a linear array: no secondary ones)
  if (interrupt) ep[0] = interval_exponent(d, static_cast<uint8_t>(interrupt_interval)) << 16;
  const uint32_t type = interrupt ? kEndpointTypeInterruptOut : in ? kEndpointTypeBulkIn : kEndpointTypeBulkOut;
  ep[1] = (3u << 1) | (type << 3) | (uint32_t{max_packet} << 16);
  const uint64_t dequeue = streams ? reinterpret_cast<uint64_t>(e->stream_contexts.data()) : e->ring.address() | e->ring.cycle();
  ep[2] = static_cast<uint32_t>(dequeue);
  ep[3] = static_cast<uint32_t>(dequeue >> 32);
  ep[4] = interrupt ? (uint32_t{max_packet} << 16) | max_packet : 4096;  // (interrupt:) max ESIT payload; average TRB length

  Trb completion;
  if (!run_command(reinterpret_cast<uint64_t>(d.input_context.data()),
                   (kTrbConfigureEndpoint << 10) | (uint32_t{d.slot} << 24), &completion)) {
    release_bulk(*e);
    return false;
  }
  e->active = true;
  return true;
}

bool XhciController::submit_bulk(uint32_t port, uint8_t endpoint_address, uint16_t stream, ByteView data, uint32_t* token) {
  kernel::ScopedMutex lock_guard(lock_);
  const uint32_t length = static_cast<uint32_t>(data.size());
  if (!handle_valid(port) || !devices_[port].present || data.size() > 0x10000) return false;
  const uint64_t address = reinterpret_cast<uint64_t>(data.data());
  if (length && ((address & ~0xFFFFull) != ((address + length - 1) & ~0xFFFFull) || !dma_reachable(data.data()))) return false;
  Device& d = devices_[port];
  for (BulkEndpoint& e : d.bulk) {
    if (!e.active || e.address != endpoint_address) continue;
    if (e.streams ? stream == 0 || stream > e.streams : stream != 0) return false;
    uint32_t free = kMaxPendingBulk;
    for (uint32_t i = 0; i < kMaxPendingBulk && free == kMaxPendingBulk; ++i)
      if (!pending_[i].used) free = i;
    if (free == kMaxPendingBulk) return false;
    xhci::ProducerRing& ring = e.streams ? e.stream_rings[stream - 1] : e.ring;
    PendingBulk& p = pending_[free];
    p = PendingBulk{};
    p.used = true;
    p.slot = d.slot;
    p.context_id = e.context_id;
    p.port = port;
    p.length = length;
    p.stream = stream;
    p.trb = ring.push(address, length & 0x1FFFF, (kTrbNormal << 10) | kTrbIoc | kTrbInterruptOnShortPacket);
    ring_doorbell(d.slot, e.context_id | (uint32_t{stream} << 16));   // (DB target: the endpoint; DB stream id in bits 31:16)
    *token = free;
    return true;
  }
  return false;
}

// Stop Endpoint (every stream of it stops where it is), Set TR Dequeue Pointer for the transfer's stream (or ring) to the next free TRB,
// so the controller never looks at the abandoned one, and a doorbell for each stream that still has transfers queued, which restarts it.
bool XhciController::cancel_bulk(uint32_t port, uint32_t token) {
  kernel::ScopedMutex lock_guard(lock_);
  if (token >= kMaxPendingBulk || !pending_[token].used || pending_[token].port != port || !handle_valid(port) || !devices_[port].present) return false;
  pump_events();
  PendingBulk& p = pending_[token];
  if (p.done) {   // it ended after all
    p = PendingBulk{};
    return true;
  }
  Device& d = devices_[port];
  for (BulkEndpoint& e : d.bulk) {
    if (!e.active || e.context_id != p.context_id) continue;
    Trb completion;
    const uint32_t target = (uint32_t{e.context_id} << 16) | (uint32_t{d.slot} << 24);
    run_command(0, (kTrbStopEndpoint << 10) | target, &completion);   // (fails harmlessly if it already stopped)
    pump_events();   // a transfer that finished meanwhile
    if (p.done) {
      p = PendingBulk{};
    } else {
      xhci::ProducerRing& ring = e.streams ? e.stream_rings[p.stream - 1] : e.ring;
      const uint64_t next = ring.next_address() | ring.cycle() | (e.streams ? (1u << 1) : 0u);   // DCS, and SCT 1 for a stream
      // The stream id is in the status dword (bits 31:16) of the Set TR Dequeue Pointer TRB; the command ring takes no status, so it goes
      // through push's status argument.
      const uint64_t trb = command_ring_.push(next, uint32_t{p.stream} << 16, (kTrbSetTrDequeuePointer << 10) | target);
      ring_doorbell(0, 0);
      if (!wait_event(kTrbCommandCompletion, trb, &completion, kRingTimeoutMs) || completion_code(completion.status) != kCompletionSuccess) return false;
      p = PendingBulk{};
    }
    // Restart the streams (or the ring) that still have work.
    if (e.streams) {
      for (uint32_t s = 1; s <= e.streams; ++s)
        for (const PendingBulk& q : pending_)
          if (q.used && !q.done && q.slot == d.slot && q.context_id == e.context_id && q.stream == s) {
            ring_doorbell(d.slot, e.context_id | (s << 16));
            break;
          }
    } else {
      ring_doorbell(d.slot, e.context_id);
    }
    return true;
  }
  return false;
}

bool XhciController::poll_bulk(uint32_t port, uint32_t token, bool* ok, uint32_t* transferred) {
  kernel::ScopedMutex lock_guard(lock_);
  *ok = false;
  *transferred = 0;
  if (token >= kMaxPendingBulk || !pending_[token].used || pending_[token].port != port) return true;   // (not a transfer: nothing to wait for)
  pump_events();
  PendingBulk& p = pending_[token];
  if (!p.done && handle_valid(port) && !(read32(port_register(devices_[port].root_port)) & kPortConnected)) p.done = true;   // unplugged: it will not end by itself
  if (!p.done) return false;
  *ok = p.ok;
  *transferred = p.transferred;
  p = PendingBulk{};
  return true;
}

bool XhciController::bulk_transfer(uint32_t port, uint8_t endpoint_address, ByteView data, uint32_t* transferred) {
  kernel::ScopedMutex lock_guard(lock_);
  if (transferred) *transferred = 0;
  const uint32_t length = static_cast<uint32_t>(data.size());
  if (!handle_valid(port) || !devices_[port].present || data.size() > 0x10000) return false;
  const uint64_t address = reinterpret_cast<uint64_t>(data.data());
  if (length && ((address & ~0xFFFFull) != ((address + length - 1) & ~0xFFFFull) || !dma_reachable(data.data())))
    return false;
  Device& d = devices_[port];
  for (BulkEndpoint& e : d.bulk) {
    if (!e.active || e.address != endpoint_address) continue;
    const uint64_t trb = e.ring.push(address, length & 0x1FFFF,
                                     (kTrbNormal << 10) | kTrbIoc | kTrbInterruptOnShortPacket);
    ring_doorbell(d.slot, e.context_id);
    Trb event;
    // Wait in slices so that a device unplugged in the middle of the transfer is noticed at once, not after the full timeout.
    bool arrived = false;
    for (uint32_t waited = 0; waited < 5000 && !arrived; waited += 100) {
      arrived = wait_event(kTrbTransferEvent, trb, &event, 100);
      if (!arrived && (!d.present || !(read32(port_register(d.root_port)) & kPortConnected))) return false;
    }
    if (!arrived) return false;
    const uint32_t code = completion_code(event.status);
    const uint32_t residual = event.status & 0xFFFFFF;
    if (transferred) *transferred = residual <= length ? length - residual : 0;
    return code == kCompletionSuccess || code == kCompletionShortPacket;
  }
  return false;
}

// Makes an endpoint take new requests after one that failed or never ended: out of the halted state (Reset Endpoint), or stopped where it still waits
// for the device (Stop Endpoint), and its ring abandoned where it stands: it goes on at the next free TRB.
bool XhciController::restart_endpoint(Device& d, uint32_t context_id, xhci::ProducerRing& ring) {
  constexpr uint32_t kRunning = 1, kHalted = 2;
  const uint32_t target = (context_id << 16) | (uint32_t{d.slot} << 24);
  ByteView context;
  if (!d.output_context.try_subview(Slice(uint64_t{context_id} * context_size_, 4), &context)) [[unlikely]] return false;
  const uint32_t state = *reinterpret_cast<volatile const uint32_t*>(context.data()) & 7;   // (the controller writes it; contexts are 32-byte aligned)
  Trb completion;
  if (state == kHalted) {
    if (!run_command(0, (kTrbResetEndpoint << 10) | target, &completion)) return false;
  } else if (state == kRunning) {
    if (!run_command(0, (kTrbStopEndpoint << 10) | target, &completion) &&
        !run_command(0, (kTrbResetEndpoint << 10) | target, &completion))   // (it halted just before the command)
      return false;
  }
  const uint64_t next_trb = ring.next_address();  // may wrap, so ask for the cycle state afterwards
  return run_command(next_trb | ring.cycle(), (kTrbSetTrDequeuePointer << 10) | target, &completion);
}

bool XhciController::reset_bulk_endpoint(uint32_t port, uint8_t endpoint_address) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  Device& d = devices_[port];
  for (BulkEndpoint& e : d.bulk) {
    if (!e.active || e.address != endpoint_address) continue;
    return restart_endpoint(d, e.context_id, e.ring);
  }
  return false;
}

// -------------------------------------------------------- isochronous endpoints

XhciController::IsoEndpoint* XhciController::find_iso(uint32_t port, uint8_t endpoint_address) {
  if (!handle_valid(port) || !devices_[port].present) return nullptr;
  for (UniquePointer<IsoEndpoint>& e : devices_[port].iso)
    if (e && e->address == endpoint_address) return e.get();
  return nullptr;
}

void XhciController::release_iso(Device& d, IsoEndpoint& e) {
  e.ring.release(allocator_);
  release_view(allocator_, e.buffer);
  for (UniquePointer<IsoEndpoint>& slot : d.iso)
    if (slot.get() == &e) slot.reset();
}

// Queues the slot's TD: one isochronous TRB that moves the slot's bytes in the next service interval (SIA: start as soon as the endpoint is ready).
void XhciController::arm_iso_slot(Device& d, IsoEndpoint& e, uint32_t slot) {
  const uint64_t address = reinterpret_cast<uint64_t>(e.buffer.data()) + uint64_t{slot} * e.max_packet;
  const uint32_t length = e.in ? e.max_packet : e.length[slot];
  e.trb[slot] = e.ring.push(address, length & 0x1FFFF, (kTrbIsoch << 10) | kTrbIoc | kTrbStartIsochAsap | (e.in ? kTrbInterruptOnShortPacket : 0));
  e.done[slot] = false;
  (void)d;
}

void XhciController::handle_iso_event(IsoEndpoint& e, const Trb& event) {
  // Events come in ring order; one with a pointer that is not an outstanding TD (a ring underrun or overrun) says nothing about a slot.
  uint32_t found = IsoEndpoint::kSlots;
  for (uint32_t k = 0; k < e.count; ++k) {
    const uint32_t slot = (e.head + k) % IsoEndpoint::kSlots;
    if (e.trb[slot] == event.parameter && !e.done[slot]) {
      found = slot;
      break;
    }
  }
  if (found == IsoEndpoint::kSlots) return;
  const uint32_t code = completion_code(event.status);
  if (code != kCompletionSuccess && code != kCompletionShortPacket) ++e.errors;
  if (e.in) {
    const uint32_t residual = event.status & 0xFFFFFF;
    e.length[found] = (code == kCompletionSuccess || code == kCompletionShortPacket) && residual <= e.max_packet ? e.max_packet - residual : 0;
    e.done[found] = true;
    ++e.completed;
    return;
  }
  e.done[found] = true;
  while (e.count > 0 && e.done[e.head]) {   // retire what is finished, oldest first
    e.done[e.head] = false;
    e.head = (e.head + 1) % IsoEndpoint::kSlots;
    --e.count;
    ++e.completed;
  }
}

bool XhciController::start_iso_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || max_packet == 0 || max_packet > 1024 || interval == 0 || interval > 16) return false;
  Device& d = devices_[port];
  if (IsoEndpoint* running = find_iso(port, endpoint_address)) return running->max_packet == max_packet;   // already running as asked
  UniquePointer<IsoEndpoint>* free_slot = nullptr;
  for (UniquePointer<IsoEndpoint>& slot : d.iso)
    if (!slot && !free_slot) free_slot = &slot;
  if (!free_slot) return false;
  UniquePointer<IsoEndpoint> e = UniquePointer<IsoEndpoint>::make(allocator_);
  if (!e) [[unlikely]] return false;

  const bool in = endpoint_address & 0x80;
  const uint8_t dci = (endpoint_address & 0x0F) * 2 + (in ? 1 : 0);
  e->in = in;
  e->address = endpoint_address;
  e->context_id = dci;
  e->max_packet = max_packet;
  e->buffer = allocate_dma_view<uint8_t>(allocator_, uint64_t{IsoEndpoint::kSlots} * max_packet, 64);
  if (e->buffer.empty() || !e->ring.init(allocator_) || !dma_reachable(e->buffer.data())) {
    e->ring.release(allocator_);
    release_view(allocator_, e->buffer);
    return false;
  }
  e->buffer.fill(0);

  // Interval is 2^n * 125 us. Full speed counts 1 ms frames and bInterval is an exponent there as well; high and super speed bInterval is the exponent plus one.
  uint32_t n = (interval - 1) + (d.speed_id <= 2 ? 3 : 0);
  if (n > 15) n = 15;
  e->interval_us = 125u << n;

  d.input_context.fill(0);
  if (dci > d.context_entries) d.context_entries = dci;
  const ArrayView<uint32_t> control = context_at(d.input_context, 0);
  control[1] = (1u << 0) | (1u << dci);
  const ArrayView<uint32_t> slot = context_at(d.input_context, 1);
  slot.copy_from(context_at(d.output_context, 0).first(8));
  slot[0] = (slot[0] & ~(0x1Fu << 27)) | (uint32_t{d.context_entries} << 27);
  constexpr uint32_t kEndpointTypeIsochOut = 1, kEndpointTypeIsochIn = 5;
  const ArrayView<uint32_t> ep = context_at(d.input_context, dci + 1);
  ep[0] = n << 16;
  ep[1] = ((in ? kEndpointTypeIsochIn : kEndpointTypeIsochOut) << 3) | (uint32_t{max_packet} << 16);   // CErr 0: isochronous transfers are not retried
  const uint64_t ring = e->ring.address() | e->ring.cycle();
  ep[2] = static_cast<uint32_t>(ring);
  ep[3] = static_cast<uint32_t>(ring >> 32);
  ep[4] = (uint32_t{max_packet} << 16) | max_packet;   // max ESIT payload, average TRB length

  Trb completion;
  if (!run_command(reinterpret_cast<uint64_t>(d.input_context.data()), (kTrbConfigureEndpoint << 10) | (uint32_t{d.slot} << 24), &completion)) {
    e->ring.release(allocator_);
    release_view(allocator_, e->buffer);
    return false;
  }
  IsoEndpoint& ref = *e;
  *free_slot = util::move(e);
  if (ref.in) {   // listen from the start: every slot is a TD waiting for its interval
    for (uint32_t k = 0; k < IsoEndpoint::kSlots; ++k) arm_iso_slot(d, ref, k);
    ref.count = IsoEndpoint::kSlots;
    ring_doorbell(d.slot, ref.context_id);
  }
  return true;
}

void XhciController::stop_iso_endpoint(uint32_t port, uint8_t endpoint_address) {
  kernel::ScopedMutex lock_guard(lock_);
  IsoEndpoint* e = find_iso(port, endpoint_address);
  if (!e) return;
  Device& d = devices_[port];
  Trb completion;
  run_command(0, (kTrbStopEndpoint << 10) | (uint32_t{e->context_id} << 16) | (uint32_t{d.slot} << 24), &completion);
  // drop the endpoint from the device's configuration so that its bandwidth is free again
  d.input_context.fill(0);
  const ArrayView<uint32_t> control = context_at(d.input_context, 0);
  control[0] = 1u << e->context_id;   // drop
  control[1] = 1u << 0;               // (the slot context is re-evaluated)
  const ArrayView<uint32_t> slot = context_at(d.input_context, 1);
  slot.copy_from(context_at(d.output_context, 0).first(8));
  slot[0] = (slot[0] & ~(0x1Fu << 27)) | (uint32_t{d.context_entries} << 27);
  run_command(reinterpret_cast<uint64_t>(d.input_context.data()), (kTrbConfigureEndpoint << 10) | (uint32_t{d.slot} << 24), &completion);
  pump_events();   // whatever the controller reported on its way out
  release_iso(d, *e);
}

uint32_t XhciController::iso_interval_us(uint32_t port, uint8_t endpoint_address) {
  kernel::ScopedMutex lock_guard(lock_);
  const IsoEndpoint* e = find_iso(port, endpoint_address);
  return e ? e->interval_us : 0;
}

uint32_t XhciController::iso_free_packets(uint32_t port, uint8_t endpoint_address) {
  kernel::ScopedMutex lock_guard(lock_);
  IsoEndpoint* e = find_iso(port, endpoint_address);
  if (!e || e->in) return 0;
  pump_events();
  return IsoEndpoint::kSlots - e->count;
}

bool XhciController::iso_submit(uint32_t port, uint8_t endpoint_address, ConstByteView packet) {
  kernel::ScopedMutex lock_guard(lock_);
  IsoEndpoint* e = find_iso(port, endpoint_address);
  if (!e || e->in || packet.size() > e->max_packet) return false;
  pump_events();
  if (e->count == IsoEndpoint::kSlots) return false;
  const uint32_t slot = e->tail;
  e->buffer.subview(uint64_t{slot} * e->max_packet, packet.size()).copy_from(packet);
  e->length[slot] = static_cast<uint16_t>(packet.size());
  e->tail = (slot + 1) % IsoEndpoint::kSlots;
  ++e->count;
  arm_iso_slot(devices_[port], *e, slot);
  ring_doorbell(devices_[port].slot, e->context_id);
  return true;
}

uint64_t XhciController::iso_completed_packets(uint32_t port, uint8_t endpoint_address) {
  kernel::ScopedMutex lock_guard(lock_);
  IsoEndpoint* e = find_iso(port, endpoint_address);
  if (!e) return 0;
  pump_events();
  return e->completed;
}

bool XhciController::iso_receive(uint32_t port, uint8_t endpoint_address, ByteView out, uint16_t* length) {
  kernel::ScopedMutex lock_guard(lock_);
  IsoEndpoint* e = find_iso(port, endpoint_address);
  if (!e || !e->in) return false;
  pump_events();
  const uint32_t slot = e->head;
  if (!e->done[slot]) return false;
  const uint16_t received = e->length[slot];
  out.copy_from(ConstByteView(e->buffer).subview(uint64_t{slot} * e->max_packet, received).at_most(out.size()));   // as much as fits
  if (length) *length = received;
  e->length[slot] = 0;
  e->head = (slot + 1) % IsoEndpoint::kSlots;
  arm_iso_slot(devices_[port], *e, slot);   // the slot listens again, at the end of the ring
  ring_doorbell(devices_[port].slot, e->context_id);
  return true;
}

}  // namespace hardware
