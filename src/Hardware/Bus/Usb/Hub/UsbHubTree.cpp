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


#include "Hardware/Bus/Usb/Hub/UsbHubTree.hpp"
#include "Hardware/Bus/Usb/UsbDescriptors.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware {

using namespace usbhub;

namespace {
constexpr uint32_t kMaxAttempts = 3;
constexpr uint32_t kDebounceStableMs = 100, kDebounceStepMs = 25, kDebounceLimitMs = 1500;   // USB 2.0 7.1.7.3 (TATTDB)
constexpr uint32_t kResetStepMs = 10, kResetLimitMs = 800, kResetRecoveryMs = 10;            // 7.1.7.5 (TDRST up to 20 ms), 7.1.7.3 (TRSTRCY)
constexpr uint32_t kMinPowerGoodMs = 100;
constexpr uint32_t kFallbackPollInterval = 4;     // without a status change pipe: look at every port each 4th poll
constexpr uint32_t kSettleSteps = 512;

bool is_low_or_full(UsbSpeed speed) { return speed == UsbSpeed::Low || speed == UsbSpeed::Full; }
}  // namespace

// ------------------------------------------------------------------- requests

Optional<PortStatus> UsbHubTree::port_status(const Hub& hub, uint8_t port) {
  uint8_t bytes[4] = {};
  if (!host_.hub_controller().control_in(hub.handle, kTypePortIn, kRequestGetStatus, kPortStatusPlain, port, ByteView(bytes)))
      [[unlikely]]
    return {};
  return parse_port_status(ConstByteView(bytes), hub.descriptor.super_speed);
}

bool UsbHubTree::clear_port_feature(const Hub& hub, uint8_t port, uint16_t feature) {
  return host_.hub_controller().control_out(hub.handle, kTypePortOut, kRequestClearFeature, feature, port);
}

bool UsbHubTree::set_port_feature(const Hub& hub, uint8_t port, uint16_t feature) {
  return host_.hub_controller().control_out(hub.handle, kTypePortOut, kRequestSetFeature, feature, port);
}

// Acknowledges every change the status reports, so that the hub reports the next one.
void UsbHubTree::clear_changes(const Hub& hub, uint8_t port, const PortStatus& status) {
  if (status.connect_changed()) (void)clear_port_feature(hub, port, kPortConnectionChange);
  if (status.enable_changed()) (void)clear_port_feature(hub, port, kPortEnableChange);
  if (status.suspend_changed()) (void)clear_port_feature(hub, port, kPortSuspendChange);
  if (status.over_current_changed()) (void)clear_port_feature(hub, port, kPortOverCurrentChange);
  if (status.reset_changed()) (void)clear_port_feature(hub, port, kPortResetChange);
  if (status.warm_reset_changed()) (void)clear_port_feature(hub, port, kBhPortResetChange);
  if (status.link_state_changed()) (void)clear_port_feature(hub, port, kPortLinkStateChange);
  if (status.config_error_changed()) (void)clear_port_feature(hub, port, kPortConfigErrorChange);
}

void UsbHubTree::power_ports(const Hub& hub) {
  // Every port is switched on, whatever the power switching mode: a ganged or unswitched hub ignores the extra requests.
  for (uint32_t port = 1; port <= hub.descriptor.ports; ++port) (void)set_port_feature(hub, static_cast<uint8_t>(port), kPortPower);
  const uint32_t wait = hub.descriptor.power_on_to_good_ms > kMinPowerGoodMs ? hub.descriptor.power_on_to_good_ms : kMinPowerGoodMs;
  host_.hub_sleep_ms(wait);
}

bool UsbHubTree::device_present(uint32_t handle, UsbDeviceDescriptor* descriptor) {
  return host_.hub_controller().device_descriptor(handle, descriptor);
}

// ------------------------------------------------------------------- polling

bool UsbHubTree::poll(UsbHotplugEvent* event) {
  if (!event) [[unlikely]] return false;
  if (check_gone_hubs(event)) return true;
  find_new_hubs();
  for (Hub& hub : hubs_) {
    if (!hub.used) continue;
    read_status_changes(hub);
    if (hub.hub_change_pending) service_hub_status(hub);
    for (uint32_t port = 1; port <= hub.descriptor.ports; ++port) {
      Port& p = hub.ports[port - 1];
      if (!p.pending) continue;
      p.pending = false;
      if (service_port(hub, static_cast<uint8_t>(port), event)) return true;
      if (!hub.used) break;   // (the hub stopped answering and was found gone)
    }
  }
  return false;
}

void UsbHubTree::settle() {
  UsbHotplugEvent event;
  for (uint32_t step = 0; step < kSettleSteps; ++step) {
    if (poll(&event)) continue;
    bool busy = false;
    for (const Hub& hub : hubs_)
      for (uint32_t port = 0; hub.used && port < hub.descriptor.ports; ++port) busy |= hub.ports[port].pending;
    if (!busy) {
      // A hub enumerated by the last step is taken up by the next one: stop only once a poll found no new hub either.
      if (!find_new_hubs()) return;
    }
  }
}

uint32_t UsbHubTree::hub_count() const {
  uint32_t n = 0;
  for (const Hub& hub : hubs_) n += hub.used;
  return n;
}

void UsbHubTree::clear() {
  for (Hub& hub : hubs_) hub.used = false;
  for (Child& child : children_) child = Child{};
  for (uint32_t& seen : seen_) seen = 0;
}

int32_t UsbHubTree::hub_index(uint32_t handle) const {
  for (uint32_t i = 0; i < kMaxHubs; ++i)
    if (hubs_[i].used && hubs_[i].handle == handle) return static_cast<int32_t>(i);
  return -1;
}

// A hub whose handle's generation moved was unplugged (or re-enumerated): everything below it goes.
bool UsbHubTree::check_gone_hubs(UsbHotplugEvent* event) {
  IUsbHostController& controller = host_.hub_controller();
  for (uint32_t i = 0; i < kMaxHubs; ++i) {
    Hub& hub = hubs_[i];
    if (!hub.used || controller.port_generation(hub.handle) == hub.generation) continue;
    uint32_t first_child = 0;
    bool any = false;
    for (const Port& p : hub.ports)
      if (p.child && !any) any = true, first_child = host_.root_port_count() + p.child - 1;
    drop_hub(i);
    if (any) {
      *event = UsbHotplugEvent{0, first_child, false};
      return true;
    }
  }
  return false;
}

// Looks at every handle whose generation moved since the last look: a hub enumerated there is taken up. True if one was.
bool UsbHubTree::find_new_hubs() {
  IUsbHostController& controller = host_.hub_controller();
  const uint32_t handles = handle_count();
  const uint32_t roots = host_.root_port_count();
  bool added = false;
  for (uint32_t handle = 0; handle < handles; ++handle) {
    const uint32_t slot = handle < roots ? handle : kMaxRootPorts + (handle - roots);
    if (handle < roots && handle >= kMaxRootPorts) [[unlikely]] continue;
    const uint32_t generation = controller.port_generation(handle);
    if (generation == seen_[slot]) continue;
    seen_[slot] = generation;
    if (hub_index(handle) >= 0) continue;   // (re-enumerated under a managed hub: check_gone_hubs() handles that)
    UsbDeviceDescriptor descriptor;
    if (!device_present(handle, &descriptor)) continue;
    uint8_t config[512] = {};
    uint16_t length = 0;
    if (!controller.configuration_descriptor(handle, ByteView(config), &length)) continue;
    if (!is_hub(descriptor, ConstByteView(config).first(length < sizeof(config) ? length : sizeof(config)))) continue;
    added |= add_hub(handle);
  }
  return added;
}

bool UsbHubTree::add_hub(uint32_t handle) {
  IUsbHostController& controller = host_.hub_controller();
  int32_t free = -1;
  for (uint32_t i = 0; i < kMaxHubs && free < 0; ++i)
    if (!hubs_[i].used) free = static_cast<int32_t>(i);
  if (free < 0) [[unlikely]] return false;

  // Where the hub is: on a root port (tier 0), or behind the hubs its own location names.
  UsbDeviceLocation location;
  UsbSpeed speed = UsbSpeed::Unknown;
  if (handle < host_.root_port_count()) {
    UsbPortInfo info{};
    if (!controller.port_info(handle, &info)) [[unlikely]] return false;
    location.root_port = handle;
    speed = info.speed;
  } else {
    const Child& child = children_[handle - host_.root_port_count()];
    if (!child.used) [[unlikely]] return false;
    location = child.location;
    speed = child.location.speed;
  }
  if (location.tier >= kMaxTiers) [[unlikely]] return false;   // a sixth hub in a chain: USB allows five
  location.speed = speed;

  uint8_t config[512] = {};
  uint16_t config_length = 0;
  if (!controller.configuration_descriptor(handle, ByteView(config), &config_length)) [[unlikely]] return false;
  const ConstByteView configuration = ConstByteView(config).first(config_length < sizeof(config) ? config_length : sizeof(config));
  const Optional<StatusEndpoint> endpoint = find_status_endpoint(configuration);
  UsbConfigurationInfo config_info;
  if (!parse_usb_configuration(configuration, &config_info)) [[unlikely]] return false;
  if (!controller.set_configuration(handle, config_info.value)) [[unlikely]] return false;

  const bool super_speed = speed == UsbSpeed::Super || speed == UsbSpeed::SuperPlus;
  // A SuperSpeed hub learns its depth (the route string nibble it reads) before anything addresses its ports (USB 3.2 10.16.2.9).
  if (super_speed && !controller.control_out(handle, kTypeHubOut, kRequestSetHubDepth, location.tier, 0)) [[unlikely]] return false;

  uint8_t bytes[7 + 64] = {};   // the longest USB 2.0 hub descriptor: 255 ports, DeviceRemovable and PortPwrCtrlMask of 32 bytes each
  const uint16_t want = super_speed ? 12 : sizeof(bytes);
  if (!controller.control_in(handle, kTypeHubIn, kRequestGetDescriptor, uint16_t((super_speed ? kDescriptorSuperSpeedHub : kDescriptorHub) << 8),
                             0, ByteView(bytes).first(want))) [[unlikely]]
    return false;
  Optional<HubDescriptor> descriptor = parse_hub_descriptor(ConstByteView(bytes).first(want), super_speed);
  if (!descriptor.has_value()) [[unlikely]] return false;

  Hub& hub = hubs_[free];
  hub = Hub{};
  hub.handle = handle;
  hub.speed = speed;
  hub.location = location;
  hub.descriptor = *descriptor;
  hub.status_endpoint = endpoint.value_or(StatusEndpoint{});

  // A USB 3.1 hub's ports can carry SuperSpeedPlus links: the sublink speeds in its BOS descriptor say which extended status ids mean that.
  UsbDeviceDescriptor device;
  if (super_speed && device_present(handle, &device) && device.usb_version >= 0x0310) {
    uint8_t header[5] = {};
    if (controller.control_in(handle, 0x80, kRequestGetDescriptor, uint16_t(kDescriptorBos << 8), 0, ByteView(header))) {
      const uint16_t total = static_cast<uint16_t>(header[2] | (header[3] << 8));
      uint8_t bos[512] = {};
      if (total >= 5 && total <= sizeof(bos) &&
          controller.control_in(handle, 0x80, kRequestGetDescriptor, uint16_t(kDescriptorBos << 8), 0, ByteView(bos).first(total))) {
        const Optional<SublinkSpeeds> sublinks = parse_bos_sublink_speeds(ConstByteView(bos).first(total));
        if (sublinks.has_value() && sublinks->plus_ids) {
          hub.sublinks = *sublinks;
          hub.extended_status = true;
        }
      }
    }
  }

  UsbHubSetup setup;
  setup.ports = hub.descriptor.ports;
  setup.think_time = hub.descriptor.think_time;
  setup.multi_tt = false;   // the hub stays in its default single-TT setting (alternate setting 0)
  setup.super_speed = super_speed;
  if (!host_.configure_hub(handle, setup)) [[unlikely]] return false;

  hub.generation = controller.port_generation(handle);
  hub.used = true;
  power_ports(hub);
  hub.interrupt = endpoint.has_value() &&
                  controller.start_interrupt_in(handle, hub.status_endpoint.address, hub.status_endpoint.max_packet, hub.status_endpoint.interval);
  for (uint32_t port = 0; port < hub.descriptor.ports; ++port) hub.ports[port].pending = true;   // what is plugged in already
  hub.hub_change_pending = true;
  return true;
}

void UsbHubTree::read_status_changes(Hub& hub) {
  if (!hub.interrupt) {
    if (++hub.fallback_countdown < kFallbackPollInterval) return;
    hub.fallback_countdown = 0;
    for (uint32_t port = 0; port < hub.descriptor.ports; ++port) hub.ports[port].pending = true;
    hub.hub_change_pending = true;
    return;
  }
  uint8_t bitmap[64] = {};   // bit 0 the hub, bit n port n (the endpoint's packet is at most this long for 255 ports)
  uint16_t length = 0;
  const uint16_t capacity = hub.status_endpoint.max_packet < sizeof(bitmap) ? hub.status_endpoint.max_packet : sizeof(bitmap);
  if (!host_.hub_controller().poll_interrupt_in(hub.handle, hub.status_endpoint.address, ByteView(bitmap).first(capacity), &length)) return;
  if (length > capacity) length = capacity;
  hub.hub_change_pending |= length > 0 && (bitmap[0] & 1u);
  for (uint32_t port = 1; port <= hub.descriptor.ports && port / 8 < length; ++port)
    hub.ports[port - 1].pending |= (bitmap[port / 8] >> (port % 8)) & 1u;
}

// The hub's own changes: local power and over-current. Over-current that cleared means the ports lost power: switch them on again.
void UsbHubTree::service_hub_status(Hub& hub) {
  hub.hub_change_pending = false;
  IUsbHostController& controller = host_.hub_controller();
  uint8_t bytes[4] = {};
  if (!controller.control_in(hub.handle, kTypeHubIn, kRequestGetStatus, 0, 0, ByteView(bytes))) [[unlikely]] return;
  const Optional<HubStatus> status = parse_hub_status(ConstByteView(bytes));
  if (!status.has_value()) [[unlikely]] return;
  if (status->local_power_changed()) (void)controller.control_out(hub.handle, kTypeHubOut, kRequestClearFeature, kHubLocalPowerChange, 0);
  if (status->over_current_changed()) {
    (void)controller.control_out(hub.handle, kTypeHubOut, kRequestClearFeature, kHubOverCurrentChange, 0);
    if (!(status->status & 2u)) {
      power_ports(hub);
      for (uint32_t port = 0; port < hub.descriptor.ports; ++port) hub.ports[port].pending = true;
    }
  }
}

bool UsbHubTree::service_port(Hub& hub, uint8_t port, UsbHotplugEvent* event) {
  Port& p = hub.ports[port - 1];
  const Optional<PortStatus> read = port_status(hub, port);
  if (!read.has_value()) [[unlikely]] return false;   // (a hub that stopped answering is found gone by its generation)
  const PortStatus status = *read;
  clear_changes(hub, port, status);

  // Over-current switched the port off: on again once the condition is over.
  if (status.over_current_changed() && !status.over_current() && !status.powered()) {
    (void)set_port_feature(hub, port, kPortPower);
    host_.hub_sleep_ms(hub.descriptor.power_on_to_good_ms > kMinPowerGoodMs ? hub.descriptor.power_on_to_good_ms : kMinPowerGoodMs);
    p.pending = true;
  }

  const bool lost = !status.connected() || status.connect_changed() || (status.enable_changed() && !status.enabled()) ||
                    status.config_error_changed() || (status.super_speed && status.link_state() == kLinkInactive);
  if (p.child && lost) {
    const uint32_t handle = host_.root_port_count() + p.child - 1;
    release(handle);
    p.attempts = 0;
    p.pending |= status.connected();   // plugged in again (or still there after an error): enumerate it afresh next time
    *event = UsbHotplugEvent{0, handle, false};
    return true;
  }
  if (!status.connected()) {
    p.attempts = 0;
    return false;
  }
  if (p.child) return false;   // nothing new
  if (p.attempts >= kMaxAttempts) {
    if (!status.connect_changed()) return false;   // given up on this device until it is plugged in again
    p.attempts = 0;
  }
  if (attach(hub, port, status, event)) {
    p.attempts = 0;
    return true;
  }
  p.pending = ++p.attempts < kMaxAttempts;   // devices often need a second try
  return false;
}

// Waits for the connection to stay put for 100 ms (contact bounce while the plug goes in).
bool UsbHubTree::debounce(Hub& hub, uint8_t port) {
  uint32_t stable = 0;
  for (uint32_t waited = 0; waited < kDebounceLimitMs; waited += kDebounceStepMs) {
    host_.hub_sleep_ms(kDebounceStepMs);
    const Optional<PortStatus> status = port_status(hub, port);
    if (!status.has_value()) [[unlikely]] return false;
    if (status->connect_changed()) (void)clear_port_feature(hub, port, kPortConnectionChange);
    stable = status->connected() && !status->connect_changed() ? stable + kDebounceStepMs : 0;
    if (stable >= kDebounceStableMs) return true;
  }
  return false;
}

// Resets the port (a warm reset for a SuperSpeed link stuck in SS.Inactive or compliance) and waits for it to end. True when the port is
// enabled with the device still there; *after holds the status then.
bool UsbHubTree::reset_port(Hub& hub, uint8_t port, bool warm, PortStatus* after) {
  if (!set_port_feature(hub, port, warm ? kBhPortReset : kPortReset)) [[unlikely]] return false;
  for (uint32_t waited = 0; waited < kResetLimitMs; waited += kResetStepMs) {
    host_.hub_sleep_ms(kResetStepMs);
    const Optional<PortStatus> status = port_status(hub, port);
    if (!status.has_value()) [[unlikely]] return false;
    const bool done = warm ? status->warm_reset_changed() : status->reset_changed();
    if (!done || status->resetting()) continue;
    clear_changes(hub, port, *status);
    host_.hub_sleep_ms(kResetRecoveryMs);
    const Optional<PortStatus> settled = port_status(hub, port);
    if (!settled.has_value()) [[unlikely]] return false;
    *after = *settled;
    if (settled->connect_changed()) return false;   // the device went (and maybe came back) during the reset
    return settled->connected() && settled->enabled();
  }
  return false;
}

UsbDeviceLocation UsbHubTree::child_location(const Hub& hub, uint8_t port, UsbSpeed speed) const {
  UsbDeviceLocation l;
  l.parent = hub.handle;
  l.parent_port = port;
  l.tier = static_cast<uint8_t>(hub.location.tier + 1);
  l.root_port = hub.location.root_port;
  // The route string holds a hub port per tier in 4 bits; ports above 15 cannot be named there and are given as 15 (xHCI 8.9).
  const uint32_t nibble = port > 15 ? 15u : port;
  l.route = hub.location.route | (nibble << (4 * hub.location.tier));
  l.speed = speed;
  if (is_low_or_full(speed)) {
    if (hub.speed == UsbSpeed::High) {
      l.translated = true;
      l.tt_hub = hub.handle;
      l.tt_port = port;
      l.tt_multi = false;
    } else if (hub.location.translated) {   // a full-speed hub behind a high-speed one: its translator serves everything below it
      l.translated = true;
      l.tt_hub = hub.location.tt_hub;
      l.tt_port = hub.location.tt_port;
      l.tt_multi = hub.location.tt_multi;
    }
  }
  return l;
}

bool UsbHubTree::attach(Hub& hub, uint8_t port, PortStatus status, UsbHotplugEvent* event) {
  int32_t free = -1;
  for (uint32_t i = 0; i < kMaxDevices && free < 0; ++i)
    if (!children_[i].used) free = static_cast<int32_t>(i);
  if (free < 0) [[unlikely]] return false;

  const bool stuck = status.super_speed && (status.link_state() == kLinkInactive || status.link_state() == kLinkCompliance);
  if (!stuck && !debounce(hub, port)) return false;
  PortStatus after;
  if (!reset_port(hub, port, stuck, &after)) {
    // A SuperSpeed port whose hot reset did not bring the link up gets a warm reset (USB 3.2 10.3.1.6).
    if (!status.super_speed || stuck || !reset_port(hub, port, true, &after)) return false;
  }

  UsbSpeed speed = after.speed();
  if (hub.extended_status) {
    uint8_t bytes[8] = {};
    if (host_.hub_controller().control_in(hub.handle, kTypePortIn, kRequestGetStatus, kPortStatusExtended, port, ByteView(bytes))) {
      ByteReader in(ConstByteView(bytes).subview(4));
      speed = extended_port_speed(in.le32(), hub.sublinks);
    }
  }
  // A full-speed hub carries no high-speed devices; a high-speed hub no SuperSpeed ones (its SuperSpeed twin does).
  if (hub.speed != UsbSpeed::High && !status.super_speed && speed == UsbSpeed::High) [[unlikely]] speed = UsbSpeed::Full;

  const UsbDeviceLocation location = child_location(hub, port, speed);
  const uint32_t handle = host_.root_port_count() + static_cast<uint32_t>(free);
  Child& child = children_[free];
  child.used = true;
  child.hub = static_cast<uint8_t>(&hub - hubs_);
  child.port = port;
  child.location = location;
  if (!host_.enumerate_child(handle, location)) {
    host_.release_child(handle);
    child = Child{};
    return false;
  }
  hub.ports[port - 1].child = static_cast<uint8_t>(free + 1);
  *event = UsbHotplugEvent{0, handle, true};
  return true;
}

// Lets go of a device behind a hub, and of everything below it if it is a hub itself.
void UsbHubTree::release(uint32_t handle) {
  const int32_t index = hub_index(handle);
  if (index >= 0) drop_hub(static_cast<uint32_t>(index));
  if (!is_child_handle(handle)) return;
  Child& child = children_[handle - host_.root_port_count()];
  if (!child.used) return;
  Hub& parent = hubs_[child.hub];
  if (parent.used && child.port >= 1 && child.port <= parent.descriptor.ports && parent.ports[child.port - 1].child == handle - host_.root_port_count() + 1)
    parent.ports[child.port - 1].child = 0;
  child = Child{};
  host_.release_child(handle);
}

void UsbHubTree::drop_hub(uint32_t index) {
  Hub& hub = hubs_[index];
  if (!hub.used) return;
  hub.used = false;   // first, so that releasing a child that points back here finds nothing to unlink
  for (uint32_t port = 0; port < hub.descriptor.ports; ++port) {
    Port& p = hub.ports[port];
    if (!p.child) continue;
    const uint32_t handle = host_.root_port_count() + p.child - 1;
    p.child = 0;
    release(handle);
  }
}

}  // namespace hardware
