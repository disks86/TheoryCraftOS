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

#pragma once
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Usb/Hub/UsbHubTree.hpp"
#include "Hardware/Bus/Usb/Xhci/IXhciController.hpp"
#include "Hardware/Bus/Usb/Xhci/XhciRing.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/UniquePointer.hpp"
#include "uefi.hpp"

namespace hardware {

// Polling xHCI driver. initialize() takes the controller from the firmware,
// resets and starts it, then for every connected root port: resets the port,
// enables a device slot, addresses the device and reads its device descriptor.
// Devices stay addressed (slot and EP0 ring kept) for later class drivers. Hubs among them are taken up by
// the hub driver (UsbHubTree), and the devices behind them are addressed with their route string and, for
// low- and full-speed devices behind a high-speed hub, their transaction translator: they get the handles
// ("ports") after the root ports.
// shutdown() resets the controller and hands it back to the firmware. Interrupts
// are not used; every wait polls the event ring.
class XhciController final : public IXhciController, private IUsbHubHost {
 public:
  static constexpr uint32_t kMaxPorts = 32;
  static constexpr uint32_t kMaxHandles = kMaxPorts + UsbHubTree::kMaxDevices;   // root ports, then devices behind hubs

  XhciController(const IPciBus& pci, const PciDeviceInfo& device, allocators::IAllocator& allocator,
                 efi::SystemTable* st)
      : pci_(pci), device_(device), allocator_(allocator), st_(st) {}

  const char* name() const override { return "xHCI controller"; }
  // Takes the controller over and starts it. What is plugged in needs some time to appear after that (see UsbBus::initialize()), then enumerate_ports()
  // takes the devices up, and settle_hubs() those behind hubs.
  bool initialize() override;
  uint64_t connected_ports() const;       // bit n: something is plugged into root port n
  void enumerate_ports();
  void settle_hubs();
  const char* failure() const { return failure_; }   // why initialize() failed
  void shutdown() override;

  uint16_t interface_version() const override { return version_; }
  uint32_t max_device_slots() const override { return max_slots_; }
  bool uses_64_byte_contexts() const override { return context_size_ == 64; }

  uint32_t port_count() const override { return ports_ ? hubs_.handle_count() : 0; }
  bool port_info(uint32_t port, UsbPortInfo* out) const override;
  bool device_descriptor(uint32_t port, UsbDeviceDescriptor* out) const override;
  bool configuration_descriptor(uint32_t port, ByteView buffer, uint16_t* length) const override;
  bool set_configuration(uint32_t port, uint8_t configuration) override;
  bool control_out(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value,
                   uint16_t index) override;
  bool control_in(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value,
                  uint16_t index,
                  ByteView buffer) override;
  bool control_out_data(uint32_t port, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index, ConstByteView data) override;
  bool start_interrupt_in(uint32_t port, uint8_t endpoint_address, uint16_t max_packet,
                          uint8_t interval) override;
  bool poll_interrupt_in(uint32_t port, uint8_t endpoint_address, ByteView buffer, uint16_t* length) override;
  bool start_interrupt_out(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval) override;
  bool interrupt_out(uint32_t port, uint8_t endpoint_address, ConstByteView data) override;
  bool start_bulk_in_stream(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) override;
  bool start_bulk_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet) override;
  bool bulk_transfer(uint32_t port, uint8_t endpoint_address, ByteView data, uint32_t* transferred) override;
  bool reset_bulk_endpoint(uint32_t port, uint8_t endpoint_address) override;
  uint32_t max_bulk_streams(uint32_t port) const override;
  bool start_bulk_endpoint_streams(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint32_t streams) override;
  bool supports_async_bulk() const override { return true; }
  bool submit_bulk(uint32_t port, uint8_t endpoint_address, uint16_t stream, ByteView data, uint32_t* token) override;
  bool poll_bulk(uint32_t port, uint32_t token, bool* ok, uint32_t* transferred) override;
  bool cancel_bulk(uint32_t port, uint32_t token) override;
  bool supports_hotplug() const override { return true; }
  bool poll_hotplug(UsbHotplugEvent* event) override;
  uint32_t port_generation(uint32_t port) const override;
  bool supports_isochronous() const override { return true; }
  bool start_iso_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval) override;
  void stop_iso_endpoint(uint32_t port, uint8_t endpoint_address) override;
  uint32_t iso_interval_us(uint32_t port, uint8_t endpoint_address) override;
  uint32_t iso_free_packets(uint32_t port, uint8_t endpoint_address) override;
  bool iso_submit(uint32_t port, uint8_t endpoint_address, ConstByteView packet) override;
  uint64_t iso_completed_packets(uint32_t port, uint8_t endpoint_address) override;
  bool iso_receive(uint32_t port, uint8_t endpoint_address, ByteView out, uint16_t* length) override;

 private:
  struct InterruptEndpoint {
    bool active = false;
    uint8_t address = 0;      // USB endpoint address (0x81 = endpoint 1 IN)
    uint8_t context_id = 0;   // device context index used for doorbells
    uint16_t max_packet = 0;
    xhci::ProducerRing ring;
    ByteView buffer;
    uint64_t pending_trb = 0;  // the TRB the controller is working on
    bool ready = false;        // a packet is waiting in buffer
    uint16_t received = 0;
  };

  struct BulkEndpoint {
    static constexpr uint32_t kMaxStreams = 16;
    bool active = false;
    uint8_t address = 0;
    uint8_t context_id = 0;
    xhci::ProducerRing ring;                    // without streams
    uint32_t streams = 0;                       // with: stream ids 1..streams, each its own ring
    ByteView stream_contexts;                   // the stream context array (16 bytes an entry, entry 0 reserved)
    xhci::ProducerRing stream_rings[kMaxStreams];   // stream i on stream_rings[i - 1]
    ByteView out_buffer;                        // an interrupt OUT endpoint's staging buffer (DMA)
  };

  // An asynchronous bulk transfer (submit_bulk) until poll_bulk collects it; completed by the event pump.
  struct PendingBulk {
    bool used = false, done = false, ok = false;
    uint8_t slot = 0, context_id = 0;
    uint32_t port = 0, length = 0, transferred = 0;
    uint16_t stream = 0;
    uint64_t trb = 0;
  };
  static constexpr uint32_t kMaxPendingBulk = 128;

  // One isochronous endpoint: a ring of transfer descriptors of one packet each, and a buffer with one slot per descriptor. OUT: slots from head to
  // tail are queued and not yet sent. IN: every slot is armed or holds a packet nobody has taken; head is the oldest.
  struct IsoEndpoint {
    static constexpr uint32_t kSlots = 128;
    bool in = false;
    uint8_t address = 0;
    uint8_t context_id = 0;
    uint16_t max_packet = 0;
    uint32_t interval_us = 0;
    xhci::ProducerRing ring;
    ByteView buffer;           // kSlots * max_packet
    uint16_t length[kSlots] = {};
    uint64_t trb[kSlots] = {};
    bool done[kSlots] = {};
    uint32_t head = 0, tail = 0, count = 0;
    uint64_t completed = 0, errors = 0;
  };

  struct Device {
    static constexpr uint32_t kMaxEndpoints = 4;
    static constexpr uint32_t kMaxBulkEndpoints = 4;
    static constexpr uint32_t kMaxIsoEndpoints = 3;   // audio out, audio in, and a feedback endpoint
    bool present = false;
    uint8_t slot = 0;
    uint32_t speed_id = 0;
    uint32_t root_port = 0;      // the root port the device (or the chain of hubs it is behind) is plugged into
    uint16_t max_packet0 = 0;
    ByteView output_context;  // 33 contexts each (input: control + slot + 31 endpoints)
    ByteView input_context;
    xhci::ProducerRing control_ring;
    UsbDeviceDescriptor descriptor{};
    uint8_t config[1024] = {};   // the first configuration (audio devices have long ones)
    uint16_t config_length = 0;
    uint8_t configuration = 0;   // value passed to SET_CONFIGURATION, 0 = none yet
    uint8_t context_entries = 1;  // highest endpoint context index in use
    InterruptEndpoint endpoints[kMaxEndpoints];
    BulkEndpoint bulk[kMaxBulkEndpoints];
    UniquePointer<IsoEndpoint> iso[kMaxIsoEndpoints];
  };

  // Bring-up steps.
  bool take_ownership();
  bool reset();
  bool setup_memory();
  bool start();

  // Command ring / event ring.
  bool run_command(uint64_t parameter, uint32_t control, xhci::Trb* completion);
  bool wait_event(uint32_t type, uint64_t pointer, xhci::Trb* out, uint32_t timeout_ms);
  bool wait_event(uint32_t type, ArrayView<const uint64_t> pointers, xhci::Trb* out, uint32_t timeout_ms);   // for any of them (0: none)
  bool restart_endpoint(Device& d, uint32_t context_id, xhci::ProducerRing& ring);
  void ring_doorbell(uint32_t slot, uint32_t target);

  // Device enumeration.
  bool reset_port(uint32_t port);
  bool poll_root_ports(UsbHotplugEvent* event);   // with the lock held
  bool enumerate_port(uint32_t port);
  // Addresses the device: on a root port when `location` is null, else behind the hubs it names.
  bool address_device(uint32_t port, Device& d, const UsbDeviceLocation* location = nullptr);
  bool read_descriptors(uint32_t handle, Device& d);
  bool handle_valid(uint32_t handle) const { return handle < ports_ || hubs_.is_child_handle(handle); }

  // IUsbHubHost: the hub driver's way in.
  IUsbHostController& hub_controller() override { return *this; }
  uint32_t root_port_count() const override { return ports_; }
  bool configure_hub(uint32_t handle, const UsbHubSetup& setup) override;
  bool enumerate_child(uint32_t handle, const UsbDeviceLocation& location) override;
  void release_child(uint32_t handle) override;
  void hub_sleep_ms(uint32_t ms) override { delay_us(uint64_t{ms} * 1000); }
  bool update_max_packet(Device& d, uint16_t max_packet);
  bool transfer(Device& d, uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                uint16_t length, bool data_in, const uint8_t* out_data = nullptr);
  IsoEndpoint* find_iso(uint32_t port, uint8_t endpoint_address);
  void arm_iso_slot(Device& d, IsoEndpoint& e, uint32_t slot);
  void handle_iso_event(IsoEndpoint& e, const xhci::Trb& event);
  void release_iso(Device& d, IsoEndpoint& e);
  void handle_event(const xhci::Trb& event);
  void pump_events();
  void arm_endpoint(Device& d, InterruptEndpoint& e);
  bool start_in_endpoint(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint8_t interval, bool bulk);
  // interrupt_interval >= 0: an interrupt OUT endpoint with that bInterval instead of a bulk one.
  bool start_bulk(uint32_t port, uint8_t endpoint_address, uint16_t max_packet, uint32_t streams, int32_t interrupt_interval = -1);
  static uint32_t interval_exponent(const Device& d, uint8_t interval);
  void release_bulk(BulkEndpoint& e);
  void release_device(Device& d);

  bool dma_reachable(const void* p) const;
  uint64_t port_register(uint32_t port) const;
  bool wait_for(uint64_t address, uint32_t mask, uint32_t value, uint32_t timeout_ms);
  void delay_us(uint64_t us) const;
  // Context number `index` of a device or input context, as its 32-bit words (checked).
  ArrayView<uint32_t> context_at(ByteView base, uint32_t index) const {
    return base.subview(uint64_t{index} * context_size_, context_size_).cast<uint32_t>();
  }

  const IPciBus& pci_;
  PciDeviceInfo device_;
  allocators::IAllocator& allocator_;
  efi::SystemTable* st_;

  uint64_t cap_ = 0, op_ = 0, runtime_ = 0, doorbells_ = 0;
  uint16_t version_ = 0;
  uint32_t max_slots_ = 0, ports_ = 0, context_size_ = 32;
  uint32_t max_stream_array_ = 0;   // entries of a primary stream array the controller takes (HCCPARAMS1 MaxPSASize; 0: no streams)
  PendingBulk pending_[kMaxPendingBulk];

  uint64_t* dcbaa_ = nullptr;
  ArrayView<uint64_t> scratchpad_table_;   // the addresses of the pages
  uint32_t scratchpad_count_ = 0;
  xhci::ProducerRing command_ring_;
  xhci::EventRing event_ring_;
  ByteView buffer_;  // 4 KiB bounce buffer for control transfers
  mutable kernel::Mutex lock_;  // one thread in the controller at a time
  bool running_ = false;
  bool ac64_ = false;
  const char* failure_ = "it has no registers";
  bool fail(const char* why) { failure_ = why; return false; }
  bool owns_controller_ = false;  // firmware drivers are detached

  Device devices_[kMaxHandles];
  uint32_t generation_[kMaxHandles] = {};   // bumped when a device on the port (handle) is enumerated or released
  bool pending_connect_[kMaxPorts] = {};    // enumerate the port on the next poll_hotplug() (a device that came back, or a failed attempt)
  uint8_t attempts_[kMaxPorts] = {};        // failed enumerations since the device appeared
  uint32_t hotplug_cursor_ = 0;
  UsbHubTree hubs_{*this};
};

}  // namespace hardware
