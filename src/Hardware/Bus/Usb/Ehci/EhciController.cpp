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
#include "Hardware/Bus/Usb/Ehci/EhciController.hpp"
#include "Hardware/Bus/Pci/FirmwareDriverDetach.hpp"

namespace hardware {

using namespace ehci;

namespace {
constexpr uint32_t kPciCommand = 0x04;
constexpr uint32_t kPciMemorySpace = 1u << 1;
constexpr uint32_t kPciBusMaster = 1u << 2;
constexpr uint32_t kControlTimeoutMs = 2000;
constexpr uint32_t kBulkTimeoutMs = 5000;

uint32_t low(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t high(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
uint64_t address_of(const void* p) { return reinterpret_cast<uint64_t>(p); }
// The queue head a schedule link points at. Queue heads are allocated below 4 GiB in identity-mapped memory (make_queue_head checks),
// so the link's address is the head's own; the low five bits are the link's type and terminate flags.
Qh* queue_head_at(uint32_t link) { return reinterpret_cast<Qh*>(uint64_t{link & ~0x1Fu}); }
}  // namespace

// ---------------------------------------------------------------- helpers

void EhciController::delay_us(uint64_t us) const { hardware::delay_us(us); }

bool EhciController::wait_for(uint64_t address, uint32_t mask, uint32_t value, uint32_t timeout_ms) {
  for (uint32_t waited = 0; waited <= timeout_ms * 10; ++waited) {
    if ((read32(address) & mask) == value) return true;
    delay_us(100);
  }
  return false;
}

// Data buffers need 64-bit addressing above 4 GiB. (Descriptors never go there:
// they are checked separately and the segment register stays 0.)
bool EhciController::reachable(const void* p, uint64_t length) const {
  return address64_ || address_of(p) + length <= 0x100000000ull;
}

// ---------------------------------------------------------------- bring-up

bool EhciController::initialize() {
  const uint64_t bar = pci_.memory_bar(device_.address, 0);
  if (!bar) return false;
  detach_firmware_drivers(st_, device_.address);
  owns_controller_ = true;
  const uint32_t command = pci_.read32(device_.address, kPciCommand) & 0xFFFF;
  pci_.write32(device_.address, kPciCommand, command | kPciMemorySpace | kPciBusMaster);

  cap_ = bar;
  op_ = cap_ + *reinterpret_cast<volatile uint8_t*>(cap_ + kCapLength);
  const uint32_t params = read32(cap_ + kCapHcsParams);
  ports_ = params & kHcsPortCount;
  if (ports_ > kMaxPorts) ports_ = kMaxPorts;
  address64_ = read32(cap_ + kCapHccParams) & kHccAddress64;

  if (!take_ownership() || !reset() || !setup_memory() || !start()) {
    shutdown();
    return false;
  }

  // Let devices announce themselves (connect debounce), then enumerate.
  if (params & kHcsPortPower) {
    for (uint32_t port = 0; port < ports_; ++port)
      write32(port_register(port), (read32(port_register(port)) & ~kPortWriteOneToClear) | kPortPower);
  }
  delay_us(200000);
  for (uint32_t port = 0; port < ports_; ++port) {
    // Acknowledge the connect change first: one that comes after this is a device plugged in later, which poll_hotplug() takes up.
    const uint32_t status = read32(port_register(port));
    if (status & kPortConnectChange) write32(port_register(port), (status & ~kPortWriteOneToClear) | kPortConnectChange);
    if (read32(port_register(port)) & kPortConnected) enumerate_port(port);
  }
  hubs_.settle();   // the hubs among those devices, and what is plugged into them
  return true;
}

// Takes the controller from the BIOS/SMM (USB Legacy Support, in PCI config space).
bool EhciController::take_ownership() {
  uint32_t offset = (read32(cap_ + kCapHccParams) >> 8) & 0xFF;
  for (int guard = 0; offset >= 0x40 && guard < 16; ++guard) {
    const uint32_t header = pci_.read32(device_.address, offset);
    if ((header & 0xFF) == 1) {
      if (header & kLegacyBiosOwned) {
        pci_.write32(device_.address, offset, header | kLegacyOsOwned);
        for (int i = 0; i < 1000 && (pci_.read32(device_.address, offset) & kLegacyBiosOwned); ++i) delay_us(1000);
        if (pci_.read32(device_.address, offset) & kLegacyBiosOwned) return false;
      }
      pci_.write32(device_.address, offset + 4, 0);  // no system-management interrupts
      return true;
    }
    offset = (header >> 8) & 0xFF;
  }
  return true;
}

bool EhciController::reset() {
  write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) & ~kCmdRun);
  if (!wait_for(op_ + kOpUsbSts, kStsHalted, kStsHalted, 1000)) return false;
  write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) | kCmdReset);
  return wait_for(op_ + kOpUsbCmd, kCmdReset, 0, 1000);
}

bool EhciController::setup_memory() {
  async_head_ = static_cast<Qh*>(allocator_.allocate_dma(sizeof(Qh), 64));
  pool_ = allocate_dma_view<Qtd>(allocator_, kPoolQtds, 64);
  frame_list_ = allocate_dma_view<uint32_t>(allocator_, kFrameListEntries, 4096);
  buffer_ = allocate_dma_view<uint8_t>(allocator_, 8192, 4096);
  if (!async_head_ || pool_.empty() || frame_list_.empty() || buffer_.empty()) return false;
  if ((address_of(async_head_) | address_of(pool_.data()) | address_of(frame_list_.data())) >> 32) return false;
  if (!reachable(buffer_.data(), buffer_.size())) return false;

  __builtin_memset(async_head_, 0, sizeof(Qh));
  __builtin_memset(pool_.data(), 0, pool_.size_bytes());
  buffer_.fill(0);
  for (uint32_t i = 0; i < kFrameListEntries; ++i) frame_list_[i] = kLinkTerminate;
  // The list head: points to itself, marked as head of the reclamation list, never runs.
  async_head_->horizontal = low(address_of(async_head_)) | kLinkTypeQueueHead;
  async_head_->characteristics = kEndpointHeadOfList | kEndpointSpeedHigh | (64u << 16);
  async_head_->capabilities = 1u << 30;
  async_head_->overlay.next = kLinkTerminate;
  async_head_->overlay.alternate = kLinkTerminate;
  async_head_->overlay.token = kTokenHalted;
  return true;
}

bool EhciController::start() {
  write32(op_ + kOpUsbIntr, 0);  // polled
  write32(op_ + kOpCtrlDsSegment, 0);
  write32(op_ + kOpUsbSts, 0x3F);
  write32(op_ + kOpPeriodicListBase, low(address_of(frame_list_.data())));
  write32(op_ + kOpAsyncListAddr, low(address_of(async_head_)));
  write32(op_ + kOpUsbCmd, kCmdRun | kCmdAsyncEnable | kCmdPeriodicEnable | kCmdInterruptThreshold8);
  if (!wait_for(op_ + kOpUsbSts, kStsHalted, 0, 1000)) return false;
  running_ = true;
  write32(op_ + kOpConfigFlag, 1);  // route every port to this controller, not the companions
  return true;
}

void EhciController::shutdown() {
  if (cap_ && running_) {
    write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) & ~(kCmdRun | kCmdAsyncEnable | kCmdPeriodicEnable));
    wait_for(op_ + kOpUsbSts, kStsHalted, kStsHalted, 1000);
  }
  running_ = false;
  for (uint32_t i = kMaxHandles; i-- > 0;) release_device(devices_[i]);   // (devices behind hubs before the hubs)
  hubs_.clear();
  allocator_.deallocate(async_head_);
  release_view(allocator_, pool_);
  release_view(allocator_, frame_list_);
  release_view(allocator_, buffer_);
  async_head_ = nullptr;
  periodic_first_ = nullptr;

  // Give the controller back: reset it (it still points at the memory just freed)
  // and let the firmware's USB stack bind to it again.
  if (owns_controller_) {
    owns_controller_ = false;
    if (reset()) reattach_firmware_drivers(st_, device_.address);
  }
}

// ---------------------------------------------------------------- queue heads

Qh* EhciController::make_queue_head(const Device& d, uint8_t address, uint8_t endpoint, uint16_t max_packet, bool control) {
  Qh* qh = static_cast<Qh*>(allocator_.allocate_dma(sizeof(Qh), 64));
  if (!qh) [[unlikely]] return nullptr;
  if (address_of(qh) >> 32) {
    allocator_.deallocate(qh);
    return nullptr;
  }
  __builtin_memset(qh, 0, sizeof(Qh));
  const bool high_speed = d.speed == UsbSpeed::High;
  const uint32_t speed = high_speed ? kEndpointSpeedHigh : d.speed == UsbSpeed::Low ? kEndpointSpeedLow : kEndpointSpeedFull;
  qh->characteristics = (address & 0x7F) | (uint32_t{endpoint} << 8) | speed | (control ? kEndpointDataToggleFromTd : 0) |
                        (uint32_t{max_packet} << 16) | (control && !high_speed ? kEndpointControlNotHigh : 0);
  qh->capabilities = 1u << 30;  // one transaction per micro-frame
  // Full and low speed: split transactions through the translator of the high-speed hub the device hangs off (EHCI 4.12).
  if (!high_speed) qh->capabilities |= (uint32_t{d.tt_address} << kCapHubAddressShift) | (uint32_t{d.tt_port} << kCapHubPortShift);
  qh->overlay.next = kLinkTerminate;
  qh->overlay.alternate = kLinkTerminate;
  return qh;
}

void EhciController::free_queue_head(Qh* qh) { allocator_.deallocate(qh); }

// Links a finished queue head in right after the list head; the controller may be
// walking the list, so the new head points onward before anything points at it.
void EhciController::link_async(Qh* qh) {
  qh->horizontal = async_head_->horizontal;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  async_head_->horizontal = low(address_of(qh)) | kLinkTypeQueueHead;
}

// Interrupt queue heads form one chain that every frame-list entry starts at: a
// new head goes first, so each entry is valid before and after it is rewritten.
void EhciController::link_periodic(Qh* qh) {
  qh->horizontal = periodic_first_ ? low(address_of(periodic_first_)) | kLinkTypeQueueHead : kLinkTerminate;
  periodic_first_ = qh;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  for (uint32_t i = 0; i < kFrameListEntries; ++i) frame_list_[i] = low(address_of(qh)) | kLinkTypeQueueHead;
}

// Takes a queue head out of the asynchronous ring, then rings the async advance doorbell: once the controller answers, it has let go of
// every head it might have been holding on to (EHCI 4.8.2), and the head can be freed.
void EhciController::unlink_async(Qh* qh) {
  if (!qh || !async_head_) return;
  Qh* previous = async_head_;
  bool found = false;
  for (uint32_t n = 0; n < 4 * kMaxHandles * (kMaxEndpoints + 1) && !found; ++n) {
    Qh* next = queue_head_at(previous->horizontal);
    if (next == async_head_) break;   // around the ring: not linked
    if (next == qh) {
      previous->horizontal = qh->horizontal;
      found = true;
    } else {
      previous = next;
    }
  }
  if (!found || !running_) return;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  write32(op_ + kOpUsbSts, kStsAsyncAdvance);   // (write-one-to-clear: a stale acknowledgement)
  write32(op_ + kOpUsbCmd, read32(op_ + kOpUsbCmd) | kCmdAsyncAdvance);
  if (!wait_for(op_ + kOpUsbSts, kStsAsyncAdvance, kStsAsyncAdvance, 50)) [[unlikely]] delay_us(2000);
  write32(op_ + kOpUsbSts, kStsAsyncAdvance);
}

// Takes a queue head out of the periodic chain (and the frame list when it was the first), then waits out the frame the controller may
// still be working on it in.
void EhciController::unlink_periodic(Qh* qh) {
  if (!qh || !periodic_first_) return;
  if (periodic_first_ == qh) {
    periodic_first_ = (qh->horizontal & kLinkTerminate) ? nullptr : queue_head_at(qh->horizontal);
    const uint32_t entry = periodic_first_ ? low(address_of(periodic_first_)) | kLinkTypeQueueHead : kLinkTerminate;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < kFrameListEntries; ++i) frame_list_[i] = entry;
  } else {
    for (Qh* previous = periodic_first_; previous && !(previous->horizontal & kLinkTerminate);) {
      Qh* next = queue_head_at(previous->horizontal);
      if (next == qh) {
        previous->horizontal = qh->horizontal;
        break;
      }
      previous = next;
    }
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  if (running_) delay_us(2000);   // two frames: whatever the controller cached of the chain is used up
}

// After a stall, error or timeout: park the queue head, wait for the controller
// to let go of it, then give it an empty, healthy queue (data toggle 0).
void EhciController::recover_queue_head(Qh* qh) {
  qh->overlay.token = kTokenHalted;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  delay_us(2000);
  qh->overlay.next = kLinkTerminate;
  qh->overlay.alternate = kLinkTerminate;
  qh->overlay.token = 0;
}

void EhciController::fill_qtd(Qtd* qtd, uint32_t pid, uint64_t data, uint32_t bytes, uint32_t toggle,
                              bool interrupt_on_complete) {
  __builtin_memset(qtd, 0, sizeof(Qtd));
  qtd->next = kLinkTerminate;
  qtd->alternate = kLinkTerminate;
  qtd->token = kTokenActive | pid | kTokenErrorCount3 | (interrupt_on_complete ? kTokenInterruptOnComplete : 0) |
               (bytes << 16) | (toggle ? kTokenToggle : 0);
  if (!bytes) return;
  qtd->buffer[0] = low(data);
  qtd->buffer_high[0] = high(data);
  for (uint32_t i = 1; i < 5; ++i) {
    const uint64_t page = (data & ~0xFFFull) + uint64_t{i} * 4096;
    qtd->buffer[i] = low(page);
    qtd->buffer_high[i] = high(page);
  }
}

// Runs `count` consecutive pool descriptors on a queue head and waits for them.
// *remaining receives the bytes that were not transferred.
bool EhciController::run(Qh* qh, ArrayView<Qtd> descriptors, uint32_t timeout_ms, uint32_t* remaining) {
  const uint64_t count = descriptors.size();
  for (uint64_t i = 0; i + 1 < count; ++i) descriptors[i].next = low(address_of(&descriptors[i + 1]));
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  qh->overlay.alternate = kLinkTerminate;
  qh->overlay.next = low(address_of(descriptors.data()));  // idle queue: the controller picks it up on its next visit

  bool done = false, failed = false;
  for (uint32_t waited = 0; waited <= timeout_ms * 10 && !done && !failed; ++waited) {
    done = true;
    for (Qtd& qtd : descriptors) {
      const uint32_t token = reinterpret_cast<volatile Qtd*>(&qtd)->token;
      if (token & (kTokenHalted | kTokenErrors)) {
        failed = true;
        break;
      }
      if (token & kTokenActive) done = false;
    }
    if (!done && !failed) delay_us(100);
  }
  if (!done || failed) {
    recover_queue_head(qh);
    return false;
  }
  uint32_t left = 0;
  for (const Qtd& qtd : descriptors) left += (qtd.token >> 16) & 0x7FFF;
  if (remaining) *remaining = left;
  return true;
}

// ---------------------------------------------------------------- ports

bool EhciController::port_info(uint32_t port, UsbPortInfo* out) const {
  if (hubs_.is_child_handle(port) && out) {   // a device behind a hub: as it was enumerated
    kernel::ScopedMutex lock_guard(lock_);
    out->connected = devices_[port].present;
    out->speed = devices_[port].present ? devices_[port].speed : UsbSpeed::Unknown;
    return true;
  }
  if (port >= ports_ || !out) return false;
  const uint32_t status = read32(port_register(port));
  out->connected = status & kPortConnected;
  out->speed = (status & kPortEnabled) ? UsbSpeed::High : UsbSpeed::Unknown;
  return true;
}

// Resets a port; a device that does not come up as high speed is handed to the
// companion controller. True when a high-speed device is enabled.
bool EhciController::reset_port(uint32_t port) {
  const uint64_t reg = port_register(port);
  uint32_t status = read32(reg);
  if (!(status & kPortConnected)) return false;
  if (((status & kPortLineStatusMask) >> kPortLineStatusShift) == 1) {  // K state: low-speed device
    write32(reg, (status & ~kPortWriteOneToClear) | kPortOwner);
    return false;
  }
  write32(reg, (status & ~(kPortWriteOneToClear | kPortEnabled)) | kPortReset);
  delay_us(50000);
  write32(reg, read32(reg) & ~(kPortWriteOneToClear | kPortReset));
  if (!wait_for(reg, kPortReset, 0, 200)) return false;
  delay_us(10000);  // reset recovery
  status = read32(reg);
  write32(reg, status | kPortWriteOneToClear);  // acknowledge the change bits
  if (!(status & kPortEnabled)) {               // full speed: the companion controller's business
    write32(reg, (status & ~kPortWriteOneToClear) | kPortOwner);
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- devices

void EhciController::release_device(Device& d) {
  if (d.present) __atomic_add_fetch(&generation_[&d - devices_], 1, __ATOMIC_ACQ_REL);
  for (Endpoint& e : d.endpoints) {
    if (e.qh && e.periodic) unlink_periodic(e.qh);
    else if (e.qh) unlink_async(e.qh);
    free_queue_head(e.qh);
    allocator_.deallocate(e.qtd);
    release_view(allocator_, e.buffer);
    e = Endpoint{};
  }
  unlink_async(d.control_qh);
  free_queue_head(d.control_qh);
  d.control_qh = nullptr;
  d.present = false;
  d.address = 0;
  d.configuration = 0;
  d.config_length = 0;
}

// Control transfer on endpoint 0: setup, optional data, status. With data_in the
// data lands at buffer_ + 4096; otherwise there is no data stage.
bool EhciController::control(Device& d, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                             uint16_t length, bool data_in) {
  if (!d.control_qh || length > 4096) return false;
  const ByteView setup = buffer_.first(8);
  const ByteView data = control_data();
  ByteWriter packet(setup);
  packet.u8(request_type);
  packet.u8(request);
  packet.le16(value);
  packet.le16(index);
  packet.le16(length);
  if (data_in) data.first(length).fill(0);

  uint32_t n = 0;
  fill_qtd(&pool_[n++], kTokenPidSetup, address_of(setup.data()), 8, 0, false);
  if (data_in) fill_qtd(&pool_[n++], kTokenPidIn, address_of(data.data()), length, 1, false);
  // The status stage runs opposite to the data: out after an IN data stage, in otherwise.
  fill_qtd(&pool_[n++], data_in ? kTokenPidOut : kTokenPidIn, 0, 0, 1, true);
  return run(d.control_qh, pool_.first(n), kControlTimeoutMs, nullptr);
}

bool EhciController::enumerate_port(uint32_t port) {
  Device& d = devices_[port];
  if (!reset_port(port)) [[unlikely]] return false;
  d.speed = UsbSpeed::High;
  d.tt_address = d.tt_port = 0;
  d.root_port = port;
  return enumerate_device(port, d);
}

bool EhciController::enumerate_device(uint32_t handle, Device& d) {
  const bool high_speed = d.speed == UsbSpeed::High;
  d.control_qh = make_queue_head(d, 0, 0, high_speed ? 64 : 8, true);  // high-speed devices always have 64-byte EP0 packets
  if (!d.control_qh) [[unlikely]] return false;
  link_async(d.control_qh);
  if (!high_speed) {
    // The first 8 bytes of the device descriptor tell the real EP0 packet size of a full-speed device (a low-speed one has 8).
    if (!control(d, 0x80, 6, 0x0100, 0, 8, true)) [[unlikely]] return release_device(d), false;
    uint32_t max_packet = control_data()[7];
    if (d.speed == UsbSpeed::Low || (max_packet != 8 && max_packet != 16 && max_packet != 32 && max_packet != 64)) max_packet = 8;
    d.control_qh->characteristics = (d.control_qh->characteristics & ~(0x7FFu << 16)) | (max_packet << 16);
  }

  const uint8_t address = static_cast<uint8_t>(handle + 1);
  if (!control(d, 0x80, 6, 0x0100, 0, sizeof(UsbDeviceDescriptor), true)) return release_device(d), false;
  bytes_of(d.descriptor).copy_from(control_data().first(sizeof(UsbDeviceDescriptor)));
  if (!control(d, 0x00, 5, address, 0, 0, false)) return release_device(d), false;
  delay_us(5000);  // the device needs a moment to adopt its address
  d.control_qh->characteristics = (d.control_qh->characteristics & ~0x7Fu) | address;
  d.address = address;
  d.present = true;
  __atomic_add_fetch(&generation_[handle], 1, __ATOMIC_ACQ_REL);

  // Cache the first configuration for class drivers; a device without a readable
  // one is still enumerated, just not usable by them.
  if (control(d, 0x80, 6, 0x0200, 0, 9, true)) {
    const uint16_t total = control_data()[2] | (control_data()[3] << 8);
    if (total >= 9 && total <= sizeof(d.config) && control(d, 0x80, 6, 0x0200, 0, total, true)) {
      ByteView(d.config).copy_from(control_data().first(total));
      d.config_length = total;
    }
  }
  return true;
}

// ---------------------------------------------------------- class driver API

bool EhciController::device_descriptor(uint32_t port, UsbDeviceDescriptor* out) const {
  kernel::ScopedMutex lock_guard(lock_);
  if (port >= ports_ || !out || !devices_[port].present) return false;
  *out = devices_[port].descriptor;
  return true;
}

bool EhciController::configuration_descriptor(uint32_t port, ByteView buffer, uint16_t* length) const {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || !devices_[port].config_length || buffer.empty()) return false;
  const Device& d = devices_[port];
  buffer.copy_from(ConstByteView(d.config).first(d.config_length).at_most(buffer.size()));  // as much as fits
  if (length) *length = d.config_length;
  return true;
}

bool EhciController::set_configuration(uint32_t port, uint8_t configuration) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  Device& d = devices_[port];
  if (d.configuration == configuration) return true;
  if (!control(d, 0x00, 9, configuration, 0, 0, false)) return false;
  d.configuration = configuration;
  return true;
}

bool EhciController::control_out(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value,
                                 uint16_t index) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  return control(devices_[port], request_type, request, value, index, 0, false);
}

bool EhciController::control_in(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value,
                                uint16_t index, ByteView buffer) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || buffer.empty() || buffer.size() > 4096) return false;
  if (!control(devices_[port], request_type, request, value, index, static_cast<uint16_t>(buffer.size()), true)) return false;
  buffer.copy_from(control_data().first(buffer.size()));
  return true;
}

EhciController::Endpoint* EhciController::find_endpoint(Device& d, uint8_t address) {
  for (Endpoint& e : d.endpoints)
    if (e.active && e.address == address) return &e;
  return nullptr;
}

bool EhciController::start_interrupt_in(uint32_t port, uint8_t endpoint_address, uint16_t max_packet,
                                        uint8_t /*interval: every frame is polled*/) {
  return start_in_queue(port, endpoint_address, max_packet, true);
}

// A bulk IN endpoint with one transfer always waiting: its queue head sits in the asynchronous schedule, where the controller tries it again and
// again until the device has something to say (read with poll_interrupt_in(), like the interrupt ones).
bool EhciController::start_bulk_in_stream(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) {
  return start_in_queue(port, endpoint_address, max_packet, false);
}

bool EhciController::start_in_queue(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, bool periodic) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || !(endpoint_address & 0x80) || !max_packet) return false;
  Device& d = devices_[port];
  if (find_endpoint(d, endpoint_address)) return true;
  Endpoint* e = nullptr;
  for (Endpoint& candidate : d.endpoints)
    if (!candidate.active && !candidate.qh) {
      e = &candidate;
      break;
    }
  if (!e) return false;

  e->qh = make_queue_head(d, d.address, endpoint_address & 0x0F, max_packet, false);
  e->qtd = allocate_dma_view<Qtd>(allocator_, 1, 64).data();
  e->buffer = allocate_dma_view<uint8_t>(allocator_, max_packet < 64 ? 64 : max_packet, 64);
  if (!e->qh || !e->qtd || e->buffer.empty() || (address_of(e->qtd) >> 32) || !reachable(e->buffer.data(), max_packet)) {
    free_queue_head(e->qh);
    allocator_.deallocate(e->qtd);
    release_view(allocator_, e->buffer);
    *e = Endpoint{};
    return false;
  }
  e->address = endpoint_address;
  e->max_packet = max_packet;
  e->interrupt = true;   // (read like one)
  e->periodic = periodic;
  if (periodic) e->qh->capabilities |= kCapStartSplitMask;  // micro-frame 0 of every frame (the start-split one for full and low speed)
  if (periodic && d.speed != UsbSpeed::High) e->qh->capabilities |= kCapCompleteSplitMask;
  fill_qtd(e->qtd, kTokenPidIn, address_of(e->buffer.data()), max_packet, 0, true);
  e->qh->overlay.next = low(address_of(e->qtd));  // armed before the head becomes visible
  if (periodic) link_periodic(e->qh);
  else link_async(e->qh);
  e->active = true;
  return true;
}

bool EhciController::poll_interrupt_in(uint32_t port, uint8_t endpoint_address, ByteView buffer, uint16_t* length) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  Endpoint* e = find_endpoint(devices_[port], endpoint_address);
  if (!e || !e->interrupt) return false;
  const uint32_t token = reinterpret_cast<volatile Qtd*>(e->qtd)->token;
  if (token & kTokenActive) return false;  // nothing arrived yet
  const bool failed = token & (kTokenHalted | kTokenErrors);
  const uint32_t remaining = (token >> 16) & 0x7FFF;
  const uint32_t received = remaining <= e->max_packet ? e->max_packet - remaining : 0;  // the controller's word, kept in range
  if (!failed) {
    buffer.copy_from(ConstByteView(e->buffer).first(received).at_most(buffer.size()));  // as much as fits
    if (length) *length = static_cast<uint16_t>(received);
  } else {
    recover_queue_head(e->qh);
  }
  fill_qtd(e->qtd, kTokenPidIn, address_of(e->buffer.data()), e->max_packet, 0, true);
  e->qh->overlay.next = low(address_of(e->qtd));
  return !failed;
}

bool EhciController::start_bulk_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present || !max_packet) return false;
  Device& d = devices_[port];
  if (find_endpoint(d, endpoint_address)) return true;
  for (Endpoint& e : d.endpoints) {
    if (e.active || e.qh) continue;
    e.qh = make_queue_head(d, d.address, endpoint_address & 0x0F, max_packet, false);
    if (!e.qh) return false;
    e.address = endpoint_address;
    e.max_packet = max_packet;
    e.interrupt = false;
    link_async(e.qh);
    e.active = true;
    return true;
  }
  return false;
}

bool EhciController::bulk_transfer(uint32_t port, uint8_t endpoint_address, ByteView data, uint32_t* transferred) {
  kernel::ScopedMutex lock_guard(lock_);
  if (transferred) *transferred = 0;
  const uint32_t length = static_cast<uint32_t>(data.size());
  if (!handle_valid(port) || !devices_[port].present || data.size() > 0x10000) return false;
  Endpoint* e = find_endpoint(devices_[port], endpoint_address);
  if (!e || e->interrupt || (length && !reachable(data.data(), length))) return false;

  const uint32_t pid = (endpoint_address & 0x80) ? kTokenPidIn : kTokenPidOut;
  const uint64_t base = address_of(data.data());
  uint32_t n = 0, offset = 0;
  do {
    const uint32_t chunk = length - offset < kChunkBytes ? length - offset : kChunkBytes;
    offset += chunk;
    fill_qtd(&pool_[n++], pid, base + offset - chunk, chunk, 0, offset == length);  // toggle comes from the queue head
  } while (offset < length);

  uint32_t remaining = 0;
  if (!run(e->qh, pool_.first(n), kBulkTimeoutMs, &remaining)) return false;
  if (transferred) *transferred = remaining <= length ? length - remaining : 0;
  return true;
}

bool EhciController::reset_bulk_endpoint(uint32_t port, uint8_t endpoint_address) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!handle_valid(port) || !devices_[port].present) return false;
  Endpoint* e = find_endpoint(devices_[port], endpoint_address);
  if (!e || e->interrupt) return false;
  recover_queue_head(e->qh);
  return true;
}

// ------------------------------------------------------------- hot-plug and hubs

uint32_t EhciController::port_generation(uint32_t port) const {
  return handle_valid(port) ? __atomic_load_n(&generation_[port], __ATOMIC_ACQUIRE) : 0;
}

bool EhciController::poll_hotplug(UsbHotplugEvent* event) {
  if (!event) [[unlikely]] return false;
  {
    kernel::ScopedMutex lock_guard(lock_);
    if (!running_) return false;
    if (poll_root_ports(event)) return true;
  }
  return hubs_.poll(event);   // (outside the lock: the hub driver's requests take it themselves)
}

// Root ports: a device that went is released (the hub driver then lets go of whatever was behind it); a new one is debounced and reset,
// and enumerated if it is high speed (reset_port() hands a slower one to the companion controller, which takes it up in its own poll).
bool EhciController::poll_root_ports(UsbHotplugEvent* event) {
  for (uint32_t port = 0; port < ports_; ++port) {
    const uint64_t reg = port_register(port);
    const uint32_t status = read32(reg);
    if (status & kPortOwner) continue;   // the companion's
    const bool changed = status & kPortConnectChange;
    const bool connected = status & kPortConnected;
    if (changed) write32(reg, (status & ~kPortWriteOneToClear) | kPortConnectChange);   // acknowledge
    Device& d = devices_[port];
    if (d.present && (!connected || changed)) {   // unplugged (possibly replaced before this look: the new one comes next time)
      release_device(d);
      replugged_[port] = connected;
      *event = UsbHotplugEvent{0, port, false};
      return true;
    }
    if (!connected) {
      replugged_[port] = false;
      continue;
    }
    if (d.present || !(changed || replugged_[port])) continue;
    replugged_[port] = false;
    delay_us(100000);   // connect debounce (USB 2.0 7.1.7.3)
    if (enumerate_port(port)) {
      *event = UsbHotplugEvent{0, port, true};
      return true;
    }
  }
  return false;
}

// A high-speed hub's translator needs nothing set up on the EHCI side: each full- or low-speed queue head names it (hub address, port).
bool EhciController::configure_hub(uint32_t handle, const UsbHubSetup& setup) {
  (void)setup;
  kernel::ScopedMutex lock_guard(lock_);
  return handle_valid(handle) && devices_[handle].present;
}

bool EhciController::enumerate_child(uint32_t handle, const UsbDeviceLocation& location) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!running_ || !hubs_.is_child_handle(handle) || location.root_port >= ports_) [[unlikely]] return false;
  const bool high_speed = location.speed == UsbSpeed::High;
  const bool slow = location.speed == UsbSpeed::Full || location.speed == UsbSpeed::Low;
  // EHCI is a USB 2.0 controller: high speed directly, full and low speed only through a high-speed hub's translator.
  if (!high_speed && !(slow && location.translated)) [[unlikely]] return false;
  if (slow && (!handle_valid(location.tt_hub) || !devices_[location.tt_hub].present)) [[unlikely]] return false;
  Device& d = devices_[handle];
  release_device(d);
  d.speed = location.speed;
  d.root_port = location.root_port;
  d.tt_address = slow ? devices_[location.tt_hub].address : 0;
  d.tt_port = slow ? location.tt_port : 0;
  return enumerate_device(handle, d);
}

void EhciController::release_child(uint32_t handle) {
  kernel::ScopedMutex lock_guard(lock_);
  if (!hubs_.is_child_handle(handle)) [[unlikely]] return;
  release_device(devices_[handle]);
}

}  // namespace hardware
