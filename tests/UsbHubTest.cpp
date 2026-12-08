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


// Host-side tests for the USB hub class driver: the hub descriptor, port status and BOS parsers (with truncated and bit-flipped input),
// and UsbHubTree driving simulated USB 2.0 and SuperSpeed hubs through a fake host controller: start-up enumeration, the handles and
// locations (route string, transaction translator) of devices behind hubs, hot-plug through the status change pipe and through polling,
// nested hubs and their removal, over-current, failing devices, and SuperSpeedPlus links.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <vector>
#include "Hardware/Bus/Usb/Hub/UsbHubDescriptors.hpp"
#include "Hardware/Bus/Usb/Hub/UsbHubTree.hpp"
#include "Hardware/Bus/Usb/UsbPortWatcher.hpp"

using namespace hardware;
using namespace hardware::usbhub;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

typedef std::vector<uint8_t> Bytes;

// --- Descriptors ------------------------------------------------------------------------------------

static Bytes usb2_hub_descriptor(uint8_t ports, uint16_t characteristics, uint8_t power_good, std::vector<uint8_t> removable) {
  Bytes b = {0, kDescriptorHub, ports, uint8_t(characteristics), uint8_t(characteristics >> 8), power_good, 100};
  const size_t n = (ports + 1 + 7) / 8;
  removable.resize(n, 0);
  b.insert(b.end(), removable.begin(), removable.end());
  for (size_t i = 0; i < n; ++i) b.push_back(0xFF);   // PortPwrCtrlMask
  b[0] = uint8_t(b.size());
  return b;
}

static Bytes ss_hub_descriptor(uint8_t ports, uint16_t characteristics, uint16_t removable) {
  return {12, kDescriptorSuperSpeedHub, ports, uint8_t(characteristics), uint8_t(characteristics >> 8), 50, 0x0C, 4, 0x20, 0x00,
          uint8_t(removable), uint8_t(removable >> 8)};
}

// A BOS descriptor set: a USB 2.0 extension, a SuperSpeed capability and a SuperSpeedPlus one with the given sublink speed attributes.
static Bytes bos_with_ssp(std::vector<uint32_t> attributes) {
  Bytes b = {5, kDescriptorBos, 0, 0, 3};
  Bytes ext = {7, kDescriptorDeviceCapability, 2, 0x02, 0, 0, 0};
  Bytes ss = {10, kDescriptorDeviceCapability, 3, 0, 0x0E, 0, 1, 10, 0xFF, 0x07};
  Bytes ssp = {0, kDescriptorDeviceCapability, kCapabilitySuperSpeedPlus, 0};
  const uint32_t ssac = uint32_t(attributes.size()) - 1;
  const uint32_t attr = ssac | (((ssac + 1) / 2 - 1) << 5);
  for (int i = 0; i < 4; ++i) ssp.push_back(uint8_t(attr >> (8 * i)));
  ssp.insert(ssp.end(), {0x00, 0x11, 0, 0});
  for (uint32_t a : attributes)
    for (int i = 0; i < 4; ++i) ssp.push_back(uint8_t(a >> (8 * i)));
  ssp[0] = uint8_t(ssp.size());
  b.insert(b.end(), ext.begin(), ext.end());
  b.insert(b.end(), ss.begin(), ss.end());
  b.insert(b.end(), ssp.begin(), ssp.end());
  b[2] = uint8_t(b.size());
  b[3] = uint8_t(b.size() >> 8);
  return b;
}
// A sublink speed attribute: id, exponent (3 = Gb/s), link protocol (1 = SuperSpeedPlus), mantissa.
static uint32_t sublink(uint32_t id, uint32_t lp, uint32_t gbps, bool tx) { return id | (3u << 4) | (uint32_t(tx) << 7) | (lp << 14) | (gbps << 16); }

static void test_hub_descriptor() {
  // 4 ports, per-port power switching (01), per-port over-current (bits 4:3 = 01), TT think time 2 (bits 6:5), port indicators; port 3
  // holds a device that cannot be removed.
  const uint16_t characteristics = 0x01 | (1u << 3) | (2u << 5) | 0x80;
  const Bytes d = usb2_hub_descriptor(4, characteristics, 50, {uint8_t(1u << 3)});
  Optional<HubDescriptor> h = parse_hub_descriptor(ConstByteView(d.data(), d.size()), false);
  CHECK(h.has_value());
  CHECK(h->ports == 4 && !h->super_speed);
  CHECK(h->power_switching == PowerSwitching::PerPort && h->over_current == OverCurrent::PerPort);
  CHECK(h->think_time == 2 && h->port_indicators && !h->compound);
  CHECK(h->power_on_to_good_ms == 100 && h->control_current_ma == 100);
  CHECK(h->removable_port(1) && h->removable_port(2) && !h->removable_port(3) && h->removable_port(4));

  // Ganged switching, global over-current, compound; none switching (1X) and no over-current protection (1X).
  const Bytes ganged = usb2_hub_descriptor(7, 0x04, 1, {});
  h = parse_hub_descriptor(ConstByteView(ganged.data(), ganged.size()), false);
  CHECK(h.has_value() && h->power_switching == PowerSwitching::Ganged && h->over_current == OverCurrent::Global && h->compound && h->ports == 7);
  const Bytes none = usb2_hub_descriptor(2, 0x02 | (2u << 3), 1, {});
  h = parse_hub_descriptor(ConstByteView(none.data(), none.size()), false);
  CHECK(h.has_value() && h->power_switching == PowerSwitching::None && h->over_current == OverCurrent::None);

  // A 255-port hub: 32 bytes of DeviceRemovable.
  std::vector<uint8_t> removable(32, 0);
  removable[31] = 0x80;   // port 255
  const Bytes big = usb2_hub_descriptor(255, 0, 1, removable);
  h = parse_hub_descriptor(ConstByteView(big.data(), big.size()), false);
  CHECK(h.has_value() && h->ports == 255 && !h->removable_port(255) && h->removable_port(254));

  // The wrong type, no ports, a SuperSpeed descriptor asked for as a USB 2.0 one and the other way round.
  Bytes wrong = d;
  wrong[1] = 0x2A;
  CHECK(!parse_hub_descriptor(ConstByteView(wrong.data(), wrong.size()), false).has_value());
  Bytes zero = d;
  zero[2] = 0;
  CHECK(!parse_hub_descriptor(ConstByteView(zero.data(), zero.size()), false).has_value());
  // bLength claims more ports' bits than it carries.
  Bytes short_length = d;
  short_length[2] = 8;   // needs two DeviceRemovable bytes
  short_length[0] = 8;
  CHECK(!parse_hub_descriptor(ConstByteView(short_length.data(), short_length.size()), false).has_value());
  // bLength beyond the bytes received.
  Bytes long_length = d;
  long_length[0] = uint8_t(d.size() + 1);
  CHECK(!parse_hub_descriptor(ConstByteView(long_length.data(), long_length.size()), false).has_value());

  // SuperSpeed: 4 ports, per-port switching, device on port 2 not removable, wHubDelay 32 ns, header decode latency 4.
  const Bytes ss = ss_hub_descriptor(4, 0x01 | (1u << 3), 1u << 2);
  h = parse_hub_descriptor(ConstByteView(ss.data(), ss.size()), true);
  CHECK(h.has_value() && h->super_speed && h->ports == 4 && h->header_decode_latency == 4 && h->hub_delay_ns == 32);
  CHECK(h->power_on_to_good_ms == 100 && h->removable_port(1) && !h->removable_port(2) && h->think_time == 0);
  CHECK(!parse_hub_descriptor(ConstByteView(ss.data(), ss.size()), false).has_value());
  CHECK(!parse_hub_descriptor(ConstByteView(d.data(), d.size()), true).has_value());
  const Bytes ss16 = ss_hub_descriptor(16, 0, 0);   // more than 15 ports cannot be routed
  CHECK(!parse_hub_descriptor(ConstByteView(ss16.data(), ss16.size()), true).has_value());

  // Every truncation fails; only the whole descriptor parses.
  for (size_t n = 0; n < d.size(); ++n) CHECK(!parse_hub_descriptor(ConstByteView(d.data(), n), false).has_value());
  for (size_t n = 0; n < ss.size(); ++n) CHECK(!parse_hub_descriptor(ConstByteView(ss.data(), n), true).has_value());
  for (size_t n = 0; n < big.size() - 32; ++n) CHECK(!parse_hub_descriptor(ConstByteView(big.data(), n), false).has_value());

  // Bit flips: never read past the bytes, and whatever parses stays within its limits.
  srand(7);
  for (int round = 0; round < 20000; ++round) {
    const bool super = round & 1;
    Bytes b = super ? ss : (round & 2 ? big : d);
    const int flips = 1 + rand() % 4;
    for (int i = 0; i < flips; ++i) b[rand() % b.size()] ^= uint8_t(1u << (rand() % 8));
    const size_t length = (round % 7 == 0) ? rand() % (b.size() + 1) : b.size();
    Bytes exact(b.begin(), b.begin() + length);   // (an exactly sized heap buffer: ASan sees any overread)
    const Optional<HubDescriptor> p = parse_hub_descriptor(ConstByteView(exact.data(), exact.size()), super);
    if (!p.has_value()) continue;
    CHECK(p->ports >= 1);
    CHECK(!super || p->ports <= kMaxSuperSpeedPorts);
    CHECK(p->think_time <= 3);
  }
}

static void test_port_status() {
  const uint8_t usb2[4] = {0x03 | 0x10, 0x01 | 0x04, 0x11, 0x00};   // connected, enabled, resetting, powered, high speed; connect and reset changed
  Optional<PortStatus> s = parse_port_status(ConstByteView(usb2, 4), false);
  CHECK(s.has_value() && s->connected() && s->enabled() && s->resetting() && s->powered() && s->speed() == UsbSpeed::High);
  CHECK(s->connect_changed() && s->reset_changed() && !s->enable_changed() && !s->over_current_changed());
  const uint8_t low[4] = {0x01, 0x03, 0x00, 0x00};
  s = parse_port_status(ConstByteView(low, 4), false);
  CHECK(s.has_value() && s->speed() == UsbSpeed::Low && s->powered() && !s->enabled());
  const uint8_t full[4] = {0x03, 0x01, 0x02, 0x00};
  s = parse_port_status(ConstByteView(full, 4), false);
  CHECK(s.has_value() && s->speed() == UsbSpeed::Full && s->enable_changed());
  // SuperSpeed: power is bit 9, the link state bits 8:5 (SS.Inactive = 6), change bits for warm reset, link state and config error.
  const uint16_t ss_status = 0x01 | (6u << 5) | (1u << 9);
  const uint16_t ss_change = 0x20 | 0x40 | 0x80;
  const uint8_t ss[4] = {uint8_t(ss_status), uint8_t(ss_status >> 8), uint8_t(ss_change), 0};
  s = parse_port_status(ConstByteView(ss, 4), true);
  CHECK(s.has_value() && s->connected() && s->powered() && s->link_state() == kLinkInactive && s->speed() == UsbSpeed::Super);
  CHECK(s->warm_reset_changed() && s->link_state_changed() && s->config_error_changed() && !s->enable_changed());
  // The same bits read as a USB 2.0 hub's: bit 9 is low speed there, and the SuperSpeed-only change bits mean nothing.
  s = parse_port_status(ConstByteView(ss, 4), false);
  CHECK(s.has_value() && s->speed() == UsbSpeed::Low && !s->warm_reset_changed() && !s->link_state_changed());
  for (size_t n = 0; n < 4; ++n) CHECK(!parse_port_status(ConstByteView(usb2, n), false).has_value());
  const uint8_t hub[4] = {0x02, 0x00, 0x03, 0x00};
  Optional<HubStatus> h = parse_hub_status(ConstByteView(hub, 4));
  CHECK(h.has_value() && h->local_power_changed() && h->over_current_changed() && h->status == 2);
  for (size_t n = 0; n < 4; ++n) CHECK(!parse_hub_status(ConstByteView(hub, n)).has_value());
}

static void test_bos() {
  // Gen 1 (id 0, SuperSpeed) and Gen 2 (id 1, SuperSpeedPlus) for Rx and Tx.
  const Bytes bos = bos_with_ssp({sublink(0, 0, 5, false), sublink(0, 0, 5, true), sublink(1, 1, 10, false), sublink(1, 1, 10, true)});
  Optional<SublinkSpeeds> s = parse_bos_sublink_speeds(ConstByteView(bos.data(), bos.size()));
  CHECK(s.has_value() && s->known_ids == 0x3 && s->plus_ids == 0x2);
  CHECK(extended_port_speed(0x0001 | (1u << 4), *s) == UsbSpeed::SuperPlus);
  CHECK(extended_port_speed(0x0000, *s) == UsbSpeed::Super);
  CHECK(extended_port_speed(0x000F, *s) == UsbSpeed::Super);   // an id the hub never listed
  // Without a SuperSpeedPlus capability: no ids.
  Bytes plain = {5, kDescriptorBos, 12, 0, 1, 7, kDescriptorDeviceCapability, 2, 0x02, 0, 0, 0};
  s = parse_bos_sublink_speeds(ConstByteView(plain.data(), plain.size()));
  CHECK(s.has_value() && s->plus_ids == 0 && s->known_ids == 0);
  // Every truncation of the set fails.
  for (size_t n = 0; n < bos.size(); ++n) CHECK(!parse_bos_sublink_speeds(ConstByteView(bos.data(), n)).has_value());
  // A SuperSpeedPlus capability whose attribute count runs past its own length.
  Bytes bad = bos;
  bad[5 + 7 + 10 + 4] = 0x1F;   // SSAC 31
  CHECK(!parse_bos_sublink_speeds(ConstByteView(bad.data(), bad.size())).has_value());
  srand(11);
  for (int round = 0; round < 20000; ++round) {
    Bytes b = bos;
    const int flips = 1 + rand() % 4;
    for (int i = 0; i < flips; ++i) b[rand() % b.size()] ^= uint8_t(1u << (rand() % 8));
    const size_t length = (round % 5 == 0) ? rand() % (b.size() + 1) : b.size();
    Bytes exact(b.begin(), b.begin() + length);
    const Optional<SublinkSpeeds> p = parse_bos_sublink_speeds(ConstByteView(exact.data(), exact.size()));
    if (p.has_value()) CHECK((p->plus_ids & ~p->known_ids) == 0);
  }
}

// A configuration with one hub interface (class 9) and its interrupt IN endpoint; `extra_alt` adds the multi-TT alternate setting.
static Bytes hub_configuration(bool extra_alt, uint8_t interface_class = kClassHub) {
  Bytes b = {9, 2, 0, 0, 1, 1, 0, 0xE0, 0};
  b.insert(b.end(), {9, 4, 0, 0, 1, interface_class, 0, 1, 0});
  b.insert(b.end(), {7, 5, 0x81, 0x03, 1, 0, 12});
  if (extra_alt) {
    b.insert(b.end(), {9, 4, 0, 1, 1, interface_class, 0, 2, 0});
    b.insert(b.end(), {7, 5, 0x81, 0x03, 1, 0, 12});
  }
  b[2] = uint8_t(b.size());
  return b;
}

static void test_configuration() {
  const Bytes c = hub_configuration(true);
  Optional<StatusEndpoint> e = find_status_endpoint(ConstByteView(c.data(), c.size()));
  CHECK(e.has_value() && e->address == 0x81 && e->max_packet == 1 && e->interval == 12 && e->configuration == 1);
  const Bytes hid = hub_configuration(false, 3);
  CHECK(!find_status_endpoint(ConstByteView(hid.data(), hid.size())).has_value());
  UsbDeviceDescriptor d{};
  d.device_class = kClassHub;
  CHECK(is_hub(d, ConstByteView()));
  d.device_class = 0;
  CHECK(is_hub(d, ConstByteView(c.data(), c.size())));
  CHECK(!is_hub(d, ConstByteView(hid.data(), hid.size())));
  d.device_class = 0xFF;
  CHECK(!is_hub(d, ConstByteView(c.data(), c.size())));
  for (size_t n = 0; n < c.size(); ++n) {
    Bytes exact(c.begin(), c.begin() + n);
    (void)find_status_endpoint(ConstByteView(exact.data(), exact.size()));
    (void)is_hub(UsbDeviceDescriptor{}, ConstByteView(exact.data(), exact.size()));
  }
}

// --- A fake host controller with simulated hubs -------------------------------------------------------

struct FakeDevice {
  UsbDeviceDescriptor descriptor{};
  Bytes config;
  uint8_t configuration = 0;
  bool fail_enumeration = false;   // never answers (enumerate_child fails)
  // As a hub:
  bool hub = false, super = false;
  Bytes hub_descriptor, bos;
  int depth = -1;                  // SET_HUB_DEPTH
  bool status_pipe = true;         // has the interrupt endpoint (else the driver must poll)
  bool pipe_started = false;
  std::deque<Bytes> pipe;
  bool broken_descriptor = false;
  uint16_t hub_change = 0, hub_status = 0;
  struct Port {
    bool powered = false, connected = false, enabled = false, over_current = false;
    uint16_t change = 0;
    UsbSpeed speed = UsbSpeed::Full;
    uint8_t link = kLinkRxDetect;
    uint32_t rx_id = 0;
    FakeDevice* device = nullptr;
    int resets = 0, warm_resets = 0;
    bool reset_fails = false;
  } ports[16];
  int nports = 0;
};

static FakeDevice make_device(uint16_t vendor, uint16_t product, uint16_t bcd = 0x0200) {
  FakeDevice d;
  d.descriptor.length = 18;
  d.descriptor.descriptor_type = 1;
  d.descriptor.usb_version = bcd;
  d.descriptor.vendor_id = vendor;
  d.descriptor.product_id = product;
  d.descriptor.configuration_count = 1;
  d.config = {9, 2, 18, 0, 1, 1, 0, 0xA0, 50, 9, 4, 0, 0, 1, 3, 1, 1, 0};
  return d;
}

static FakeDevice make_hub(int ports, bool super = false, uint16_t bcd = 0x0200, uint8_t think_time = 1) {
  FakeDevice d = make_device(0x05E3, super ? 0x0626 : 0x0610, super ? 0x0300 : bcd);
  if (super) d.descriptor.usb_version = bcd < 0x0300 ? 0x0300 : bcd;
  d.descriptor.device_class = kClassHub;
  d.descriptor.device_protocol = super ? 3 : 1;
  d.hub = true;
  d.super = super;
  d.nports = ports;
  d.config = hub_configuration(!super);
  d.hub_descriptor = super ? ss_hub_descriptor(uint8_t(ports), 0x01 | (1u << 3), 0) : usb2_hub_descriptor(uint8_t(ports), 0x01 | (1u << 3) | (uint16_t(think_time) << 5), 50, {});
  return d;
}

struct FakeHost final : IUsbHostController, IUsbHubHost {
  static constexpr uint32_t kRoots = 4;
  FakeDevice* root[kRoots] = {};
  UsbSpeed root_speed[kRoots] = {};
  bool root_present[kRoots] = {};
  FakeDevice* child[UsbHubTree::kMaxDevices] = {};
  UsbDeviceLocation location[UsbHubTree::kMaxDevices];
  uint32_t generation[kRoots + UsbHubTree::kMaxDevices] = {};
  UsbHubSetup setups[kRoots + UsbHubTree::kMaxDevices];
  bool configured_hub[kRoots + UsbHubTree::kMaxDevices] = {};
  uint64_t slept_ms = 0;
  int enumerations = 0, releases = 0;
  bool refuse_interrupt = false;
  UsbHubTree tree{*this};

  // IHardware
  const char* name() const override { return "fake"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  // IUsbHostController
  UsbControllerKind kind() const override { return UsbControllerKind::Xhci; }
  uint32_t port_count() const override { return tree.handle_count(); }
  FakeDevice* device(uint32_t h) const {
    if (h < kRoots) return root_present[h] ? root[h] : nullptr;
    if (h - kRoots < UsbHubTree::kMaxDevices) return child[h - kRoots];
    return nullptr;
  }
  bool port_info(uint32_t h, UsbPortInfo* out) const override {
    if (h < kRoots) { *out = UsbPortInfo{root_present[h], root_speed[h]}; return true; }
    if (h - kRoots >= UsbHubTree::kMaxDevices) return false;
    *out = UsbPortInfo{child[h - kRoots] != nullptr, location[h - kRoots].speed};
    return true;
  }
  bool device_descriptor(uint32_t h, UsbDeviceDescriptor* out) const override {
    FakeDevice* d = device(h);
    if (!d) return false;
    *out = d->descriptor;
    return true;
  }
  bool configuration_descriptor(uint32_t h, ByteView buffer, uint16_t* length) const override {
    FakeDevice* d = device(h);
    if (!d || d->config.empty()) return false;
    buffer.copy_from(ConstByteView(d->config.data(), d->config.size()).at_most(buffer.size()));
    *length = uint16_t(d->config.size());
    return true;
  }
  bool set_configuration(uint32_t h, uint8_t c) override {
    FakeDevice* d = device(h);
    if (!d) return false;
    d->configuration = c;
    return true;
  }
  static uint16_t status_word(const FakeDevice& hub, const FakeDevice::Port& p) {
    const bool connected = p.connected && p.powered;
    uint16_t s = uint16_t(connected) | uint16_t(p.enabled) << 1 | uint16_t(p.over_current) << 3;
    if (hub.super) return uint16_t(s | uint16_t(p.link) << 5 | uint16_t(p.powered) << 9);
    s |= uint16_t(p.powered) << 8;
    if (connected && p.speed == UsbSpeed::Low) s |= 1u << 9;
    if (connected && p.speed == UsbSpeed::High) s |= 1u << 10;
    return s;
  }
  bool control_out(uint32_t h, uint8_t type, uint8_t request, uint16_t value, uint16_t index) override {
    FakeDevice* d = device(h);
    if (!d || !d->hub) return false;
    if (type == kTypeHubOut && request == kRequestSetHubDepth) {
      if (!d->super) return false;   // (a USB 2.0 hub stalls it)
      d->depth = value;
      return true;
    }
    if (type == kTypeHubOut && request == kRequestClearFeature) {
      if (value == kHubLocalPowerChange) d->hub_change &= ~1u;
      if (value == kHubOverCurrentChange) d->hub_change &= ~2u;
      return true;
    }
    if (type != kTypePortOut || index < 1 || index > d->nports) return false;
    FakeDevice::Port& p = d->ports[index - 1];
    if (request == kRequestSetFeature) {
      switch (value) {
        case kPortPower: p.powered = true; return true;
        case kPortReset:
        case kBhPortReset:
          (value == kPortReset ? p.resets : p.warm_resets)++;
          if (p.reset_fails) return true;
          if (p.connected && p.powered) {
            p.enabled = true;
            p.link = kLinkU0;
          }
          p.change |= value == kPortReset ? 0x10 : (0x10 | 0x20);
          return true;
        default: return true;
      }
    }
    if (request == kRequestClearFeature) {
      const uint16_t bits[] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 4, 8, 16, 0, 0, 0, 0, 64, 128, 0, 0, 32, 0};
      if (value < sizeof(bits) / sizeof(bits[0])) p.change &= ~bits[value];
      if (value == kPortEnable) p.enabled = false;
      if (value == kPortPower) p.powered = false;
      return true;
    }
    return false;
  }
  bool control_in(uint32_t h, uint8_t type, uint8_t request, uint16_t value, uint16_t index, ByteView buffer) override {
    FakeDevice* d = device(h);
    if (!d) return false;
    buffer.fill(0);
    if (type == 0x80 && request == kRequestGetDescriptor && value == (kDescriptorBos << 8)) {
      if (d->bos.empty()) return false;
      buffer.copy_from(ConstByteView(d->bos.data(), d->bos.size()).at_most(buffer.size()));
      return true;
    }
    if (!d->hub) return false;
    if (type == kTypeHubIn && request == kRequestGetDescriptor) {
      if ((value >> 8) != (d->super ? kDescriptorSuperSpeedHub : kDescriptorHub)) return false;
      Bytes desc = d->hub_descriptor;
      if (d->broken_descriptor) desc[0] = 3;
      buffer.copy_from(ConstByteView(desc.data(), desc.size()).at_most(buffer.size()));
      return true;
    }
    if (type == kTypeHubIn && request == kRequestGetStatus) {
      const uint8_t b[4] = {uint8_t(d->hub_status), uint8_t(d->hub_status >> 8), uint8_t(d->hub_change), uint8_t(d->hub_change >> 8)};
      buffer.copy_from(ConstByteView(b, 4).at_most(buffer.size()));
      return true;
    }
    if (type == kTypePortIn && request == kRequestGetStatus && index >= 1 && index <= d->nports) {
      const FakeDevice::Port& p = d->ports[index - 1];
      const uint16_t s = status_word(*d, p);
      uint8_t b[8] = {uint8_t(s), uint8_t(s >> 8), uint8_t(p.change), uint8_t(p.change >> 8), uint8_t(p.rx_id | (p.rx_id << 4)), 0, 0, 0};
      if (value == kPortStatusExtended && d->bos.empty()) return false;
      buffer.copy_from(ConstByteView(b, value == kPortStatusExtended ? 8 : 4).at_most(buffer.size()));
      return true;
    }
    return false;
  }
  bool start_interrupt_in(uint32_t h, uint8_t endpoint, uint16_t, uint8_t) override {
    FakeDevice* d = device(h);
    if (!d || !d->hub || !d->status_pipe || refuse_interrupt || endpoint != 0x81) return false;
    d->pipe_started = true;
    return true;
  }
  bool poll_interrupt_in(uint32_t h, uint8_t endpoint, ByteView buffer, uint16_t* length) override {
    FakeDevice* d = device(h);
    if (!d || !d->pipe_started || d->pipe.empty()) return false;
    const Bytes b = d->pipe.front();
    d->pipe.pop_front();
    buffer.copy_from(ConstByteView(b.data(), b.size()).at_most(buffer.size()));
    *length = uint16_t(b.size());
    return true;
  }
  bool start_bulk_endpoint(uint32_t, uint8_t, uint16_t) override { return false; }
  bool bulk_transfer(uint32_t, uint8_t, ByteView, uint32_t*) override { return false; }
  bool reset_bulk_endpoint(uint32_t, uint8_t) override { return false; }
  uint32_t port_generation(uint32_t h) const override { return h < kRoots + UsbHubTree::kMaxDevices ? generation[h] : 0; }
  bool supports_hotplug() const override { return true; }
  bool poll_hotplug(UsbHotplugEvent* event) override { return tree.poll(event); }

  // IUsbHubHost
  IUsbHostController& hub_controller() override { return *this; }
  uint32_t root_port_count() const override { return kRoots; }
  bool configure_hub(uint32_t h, const UsbHubSetup& setup) override {
    setups[h] = setup;
    configured_hub[h] = true;
    return device(h) != nullptr;
  }
  bool enumerate_child(uint32_t h, const UsbDeviceLocation& l) override {
    ++enumerations;
    CHECK(tree.is_child_handle(h));
    CHECK(child[h - kRoots] == nullptr);
    FakeDevice* parent = device(l.parent);
    if (!parent || !parent->hub || l.parent_port < 1 || l.parent_port > parent->nports) return false;
    FakeDevice::Port& p = parent->ports[l.parent_port - 1];
    if (!p.connected || !p.enabled || !p.device || p.device->fail_enumeration) return false;
    CHECK(l.speed == p.speed);
    child[h - kRoots] = p.device;
    location[h - kRoots] = l;
    ++generation[h];
    return true;
  }
  void release_child(uint32_t h) override {
    if (!tree.is_child_handle(h) || !child[h - kRoots]) return;
    ++releases;
    child[h - kRoots] = nullptr;
    configured_hub[h] = false;
    ++generation[h];
  }
  void hub_sleep_ms(uint32_t ms) override { slept_ms += ms; }

  // Test helpers.
  void plug_root(uint32_t r, FakeDevice* d, UsbSpeed speed) {
    root[r] = d;
    root_speed[r] = speed;
    root_present[r] = true;
    ++generation[r];
  }
  void unplug_root(uint32_t r) {
    root_present[r] = false;
    ++generation[r];
  }
  int32_t handle_of(const FakeDevice* d) const {
    for (uint32_t i = 0; i < UsbHubTree::kMaxDevices; ++i)
      if (child[i] == d) return int32_t(kRoots + i);
    return -1;
  }
  void drain() {
    UsbHotplugEvent e;
    for (int i = 0; i < 200; ++i) (void)tree.poll(&e);
  }
};

static void signal(FakeDevice& hub, int port) {
  Bytes bitmap((hub.nports + 1 + 7) / 8, 0);
  bitmap[port / 8] |= uint8_t(1u << (port % 8));
  hub.pipe.push_back(bitmap);
}
static void plug(FakeDevice& hub, int port, FakeDevice* d, UsbSpeed speed) {
  FakeDevice::Port& p = hub.ports[port - 1];
  p.device = d;
  p.connected = true;
  p.enabled = false;
  p.speed = hub.super ? (speed == UsbSpeed::SuperPlus ? UsbSpeed::SuperPlus : UsbSpeed::Super) : speed;
  p.link = hub.super ? kLinkPolling : 0;
  p.change |= 1;
  signal(hub, port);
}
static void unplug(FakeDevice& hub, int port) {
  FakeDevice::Port& p = hub.ports[port - 1];
  p.device = nullptr;
  p.connected = false;
  p.enabled = false;
  p.link = hub.super ? kLinkRxDetect : 0;
  p.change |= 1;
  signal(hub, port);
}

// Start-up: a high-speed hub on root port 1 with a full-speed keyboard on port 2, a high-speed disk on port 4, and a full-speed hub on
// port 3 with a low-speed mouse on its port 1. Everything is enumerated by settle(), with the right locations.
static void test_startup_tree() {
  FakeHost host;
  FakeDevice hub = make_hub(4, false, 0x0200, 2), keyboard = make_device(0x046D, 0xC31C), disk = make_device(0x0781, 0x5581);
  FakeDevice inner = make_hub(2), mouse = make_device(0x046D, 0xC077);
  inner.descriptor.device_protocol = 0;   // a full-speed hub
  hub.ports[1] = FakeDevice::Port{};
  hub.ports[1].device = &keyboard, hub.ports[1].connected = true, hub.ports[1].speed = UsbSpeed::Full;
  hub.ports[3].device = &disk, hub.ports[3].connected = true, hub.ports[3].speed = UsbSpeed::High;
  hub.ports[2].device = &inner, hub.ports[2].connected = true, hub.ports[2].speed = UsbSpeed::Full;
  inner.ports[0].device = &mouse, inner.ports[0].connected = true, inner.ports[0].speed = UsbSpeed::Low;
  host.plug_root(1, &hub, UsbSpeed::High);
  host.tree.settle();

  CHECK(host.tree.hub_count() == 2);
  CHECK(hub.configuration == 1 && host.configured_hub[1] && host.setups[1].ports == 4 && host.setups[1].think_time == 2 && !host.setups[1].super_speed);
  CHECK(hub.depth == -1);   // (a USB 2.0 hub is never told its depth)
  CHECK(hub.pipe_started && inner.pipe_started);
  for (int p = 0; p < 4; ++p) CHECK(hub.ports[p].powered);
  const int32_t k = host.handle_of(&keyboard), dk = host.handle_of(&disk), ih = host.handle_of(&inner), m = host.handle_of(&mouse);
  CHECK(k >= 4 && dk >= 4 && ih >= 4 && m >= 4);
  if (k < 0 || dk < 0 || ih < 0 || m < 0) return;
  const UsbDeviceLocation& kl = host.location[k - 4];
  CHECK(kl.parent == 1 && kl.parent_port == 2 && kl.tier == 1 && kl.root_port == 1 && kl.route == 0x2 && kl.speed == UsbSpeed::Full);
  CHECK(kl.translated && kl.tt_hub == 1 && kl.tt_port == 2 && !kl.tt_multi);
  const UsbDeviceLocation& dl = host.location[dk - 4];
  CHECK(dl.route == 0x4 && dl.speed == UsbSpeed::High && !dl.translated);
  const UsbDeviceLocation& il = host.location[ih - 4];
  CHECK(il.route == 0x3 && il.translated && il.tt_port == 3);
  CHECK(host.configured_hub[ih] && host.setups[ih].ports == 2);
  // The mouse behind the full-speed hub is served by the high-speed hub's translator, on the port the full-speed hub hangs off.
  const UsbDeviceLocation& ml = host.location[m - 4];
  CHECK(ml.parent == uint32_t(ih) && ml.parent_port == 1 && ml.tier == 2 && ml.route == 0x13 && ml.speed == UsbSpeed::Low);
  CHECK(ml.translated && ml.tt_hub == 1 && ml.tt_port == 3);
  CHECK(host.slept_ms < 5000);

  // Nothing more happens on its own.
  UsbHotplugEvent e;
  CHECK(!host.tree.poll(&e) && !host.tree.poll(&e));

  // A port watcher over a bus with this controller sees all of them as ordinary ports.
  struct Bus final : IUsbBus {
    FakeHost* h;
    explicit Bus(FakeHost* host) : h(host) {}
    const char* name() const override { return "bus"; }
    bool initialize() override { return true; }
    void shutdown() override {}
    uint32_t device_count() const override { return 0; }
    uint32_t controller_count() const override { return 1; }
    UsbControllerKind controller_kind(uint32_t) const override { return UsbControllerKind::Xhci; }
    uint32_t port_count(uint32_t) const override { return h->port_count(); }
    bool port_info(uint32_t, uint32_t p, UsbPortInfo* o) const override { return h->port_info(p, o); }
    bool device_descriptor(uint32_t, uint32_t p, UsbDeviceDescriptor* o) const override { return h->device_descriptor(p, o); }
    IUsbHostController* host_controller(uint32_t) override { return h; }
    bool service_hotplug() override {
      UsbHotplugEvent ev;
      bool any = false;
      for (int i = 0; i < 64 && h->poll_hotplug(&ev); ++i) any = true;
      return any;
    }
  } bus(&host);
  UsbPortWatcher watcher(&bus);
  std::vector<uint32_t> found;
  watcher.scan([&](uint32_t, IUsbHostController&, uint32_t port) { found.push_back(port); });
  CHECK(found.empty());   // (all present at attach time)
  FakeDevice pad = make_device(0x045E, 0x028E);
  plug(hub, 1, &pad, UsbSpeed::Full);
  watcher.scan([&](uint32_t, IUsbHostController&, uint32_t port) { found.push_back(port); });
  CHECK(found.size() == 1 && found[0] == uint32_t(host.handle_of(&pad)));

  // Unplug the inner hub: the mouse goes with it, and its handle's generation moves so its driver lets go.
  const uint32_t mouse_generation = host.port_generation(uint32_t(m));
  unplug(hub, 3);
  host.drain();
  CHECK(host.handle_of(&mouse) < 0 && host.handle_of(&inner) < 0 && host.port_generation(uint32_t(m)) != mouse_generation);
  CHECK(host.tree.hub_count() == 1 && host.handle_of(&keyboard) == k);

  // The root hub goes: everything behind it is released.
  host.unplug_root(1);
  CHECK(host.tree.poll(&e) && !e.connected);
  host.drain();
  CHECK(host.handle_of(&keyboard) < 0 && host.handle_of(&disk) < 0 && host.handle_of(&pad) < 0 && host.tree.hub_count() == 0);
  for (FakeDevice* c : host.child) CHECK(c == nullptr);
}

// Hot-plug through the status change pipe: events, handle reuse, a device plugged out and in again between two looks, a device that never
// enumerates (three tries, then left alone until it is plugged in again).
static void test_hotplug() {
  FakeHost host;
  FakeDevice hub = make_hub(4);
  host.plug_root(0, &hub, UsbSpeed::High);
  host.tree.settle();
  CHECK(host.tree.hub_count() == 1);
  UsbHotplugEvent e;
  CHECK(!host.tree.poll(&e));

  FakeDevice a = make_device(1, 1), b = make_device(2, 2);
  plug(hub, 2, &a, UsbSpeed::High);
  CHECK(host.tree.poll(&e) && e.connected && e.port == 4);
  CHECK(host.handle_of(&a) == 4 && host.location[0].route == 2 && !host.location[0].translated);
  CHECK(hub.ports[1].change == 0);   // every change was acknowledged
  const uint32_t g = host.port_generation(4);
  // Replaced between two looks: the old one is released (generation moves), the new one gets enumerated.
  hub.ports[1].device = &b;
  hub.ports[1].change |= 1;
  hub.ports[1].enabled = false;
  signal(hub, 2);
  CHECK(host.tree.poll(&e) && !e.connected && e.port == 4);
  CHECK(host.tree.poll(&e) && e.connected);
  CHECK(host.handle_of(&b) == 4 && host.port_generation(4) == g + 2);
  unplug(hub, 2);
  CHECK(host.tree.poll(&e) && !e.connected && e.port == 4);
  CHECK(!host.tree.poll(&e));

  FakeDevice broken = make_device(3, 3);
  broken.fail_enumeration = true;
  const int before = host.enumerations;
  plug(hub, 3, &broken, UsbSpeed::Full);
  host.drain();
  CHECK(host.enumerations - before == 3 && host.handle_of(&broken) < 0);
  CHECK(host.child[0] == nullptr);   // the failed attempts left the handle free
  // Plugged in again: three more tries.
  broken.fail_enumeration = false;
  unplug(hub, 3);
  host.drain();
  plug(hub, 3, &broken, UsbSpeed::Full);
  host.drain();
  CHECK(host.handle_of(&broken) >= 0);

  // A port whose reset never ends.
  FakeDevice stuck = make_device(4, 4);
  hub.ports[3].reset_fails = true;
  plug(hub, 4, &stuck, UsbSpeed::High);
  host.drain();
  CHECK(host.handle_of(&stuck) < 0 && hub.ports[3].resets == 3);

  // A device that drops off the bus (port disabled by the hub, still connected) is released and enumerated afresh.
  const int32_t h = host.handle_of(&broken);
  hub.ports[2].enabled = false;
  hub.ports[2].change |= 2;
  signal(hub, 3);
  CHECK(host.tree.poll(&e) && !e.connected && e.port == uint32_t(h));
  CHECK(host.tree.poll(&e) && e.connected);
  CHECK(host.handle_of(&broken) >= 0);
}

// Without a status change pipe the ports are polled every few polls.
static void test_polling_fallback() {
  FakeHost host;
  FakeDevice hub = make_hub(2);
  hub.status_pipe = false;
  host.plug_root(3, &hub, UsbSpeed::High);
  host.tree.settle();
  CHECK(host.tree.hub_count() == 1 && !hub.pipe_started);
  FakeDevice a = make_device(1, 1);
  plug(hub, 1, &a, UsbSpeed::Low);
  hub.pipe.clear();
  UsbHotplugEvent e;
  bool seen = false;
  for (int i = 0; i < 8 && !seen; ++i) seen = host.tree.poll(&e) && e.connected;
  CHECK(seen && host.handle_of(&a) >= 0);
  CHECK(host.location[host.handle_of(&a) - 4].root_port == 3 && host.location[host.handle_of(&a) - 4].translated);
}

// Over-current on a port switches it off; once over, the driver powers it again and the device comes back.
static void test_over_current() {
  FakeHost host;
  FakeDevice hub = make_hub(2);
  FakeDevice a = make_device(1, 1);
  hub.ports[0].device = &a, hub.ports[0].connected = true, hub.ports[0].speed = UsbSpeed::High;
  host.plug_root(0, &hub, UsbSpeed::High);
  host.tree.settle();
  CHECK(host.handle_of(&a) >= 0);
  FakeDevice::Port& p = hub.ports[0];
  p.powered = false, p.enabled = false, p.change |= 8 | 1;
  signal(hub, 1);
  UsbHotplugEvent e;
  CHECK(host.tree.poll(&e) && !e.connected);
  CHECK(p.powered);   // switched on again
  host.drain();
  CHECK(host.handle_of(&a) >= 0);
  // Hub-wide over-current: the change is acknowledged and every port powered again.
  hub.hub_change = 2;
  hub.ports[1].powered = false;
  Bytes bitmap = {1};
  hub.pipe.push_back(bitmap);
  host.drain();
  CHECK(hub.hub_change == 0 && hub.ports[1].powered);
}

// SuperSpeed hubs: SET_HUB_DEPTH with the tier, the SuperSpeed hub descriptor, route strings through two tiers, warm reset of an
// SS.Inactive port, and SuperSpeedPlus links read from the extended port status.
static void test_super_speed() {
  FakeHost host;
  FakeDevice hub = make_hub(4, true, 0x0320), inner = make_hub(15, true, 0x0300), disk = make_device(0x0BDA, 0x9210, 0x0320),
             ssd = make_device(0x174C, 0x2362, 0x0310), deep = make_device(5, 5, 0x0300);
  hub.bos = bos_with_ssp({sublink(0, 0, 5, false), sublink(0, 0, 5, true), sublink(1, 1, 10, false), sublink(1, 1, 10, true)});
  hub.ports[0].device = &disk, hub.ports[0].connected = true, hub.ports[0].speed = UsbSpeed::Super, hub.ports[0].rx_id = 0;
  hub.ports[1].device = &ssd, hub.ports[1].connected = true, hub.ports[1].speed = UsbSpeed::SuperPlus, hub.ports[1].rx_id = 1;
  hub.ports[3].device = &inner, hub.ports[3].connected = true, hub.ports[3].speed = UsbSpeed::Super;
  inner.ports[14].device = &deep, inner.ports[14].connected = true, inner.ports[14].speed = UsbSpeed::Super;
  inner.ports[14].link = kLinkInactive;   // needs a warm reset
  host.plug_root(2, &hub, UsbSpeed::Super);
  host.tree.settle();
  CHECK(host.tree.hub_count() == 2 && hub.depth == 0 && host.setups[2].super_speed && host.setups[2].ports == 4);
  const int32_t d = host.handle_of(&disk), s = host.handle_of(&ssd), i = host.handle_of(&inner), x = host.handle_of(&deep);
  CHECK(d >= 0 && s >= 0 && i >= 0 && x >= 0);
  if (d < 0 || s < 0 || i < 0 || x < 0) return;
  CHECK(host.location[d - 4].speed == UsbSpeed::Super && host.location[d - 4].route == 1 && !host.location[d - 4].translated);
  CHECK(host.location[s - 4].speed == UsbSpeed::SuperPlus && host.location[s - 4].route == 2);
  CHECK(inner.depth == 1 && host.setups[i].ports == 15);
  CHECK(host.location[x - 4].route == 0xF4 && host.location[x - 4].tier == 2 && host.location[x - 4].root_port == 2);
  CHECK(inner.ports[14].warm_resets >= 1);
}

// Hubs that answer with nonsense are left alone; a chain longer than USB allows stops at the fifth hub.
static void test_bad_hubs() {
  FakeHost host;
  FakeDevice hub = make_hub(2);
  hub.broken_descriptor = true;
  FakeDevice a = make_device(1, 1);
  hub.ports[0].device = &a, hub.ports[0].connected = true;
  host.plug_root(0, &hub, UsbSpeed::High);
  host.tree.settle();
  CHECK(host.tree.hub_count() == 0 && host.handle_of(&a) < 0);

  FakeHost chain_host;
  FakeDevice hubs[7];
  for (int n = 0; n < 7; ++n) hubs[n] = make_hub(1);
  for (int n = 0; n + 1 < 7; ++n) hubs[n].ports[0].device = &hubs[n + 1], hubs[n].ports[0].connected = true, hubs[n].ports[0].speed = UsbSpeed::High;
  chain_host.plug_root(0, &hubs[0], UsbSpeed::High);
  chain_host.tree.settle();
  CHECK(chain_host.tree.hub_count() == 5);
  CHECK(chain_host.handle_of(&hubs[5]) >= 0 && chain_host.location[chain_host.handle_of(&hubs[5]) - 4].route == 0x11111);
  CHECK(chain_host.handle_of(&hubs[6]) < 0);   // the sixth hub is enumerated but not used as a hub, so nothing behind it

  // Running out of handles: devices beyond kMaxDevices are not enumerated, and nothing breaks.
  FakeHost full;
  std::vector<FakeDevice> big_hubs(10), leaves(80);
  for (auto& h : big_hubs) h = make_hub(8);
  for (auto& l : leaves) l = make_device(9, 9);
  int leaf = 0;
  for (int n = 0; n < 4; ++n) full.plug_root(uint32_t(n), &big_hubs[n], UsbSpeed::High);
  for (int n = 0; n < 4; ++n)
    for (int p = 0; p < 8; ++p) {
      FakeDevice* dev = (p == 0 && n + 4 < 10) ? &big_hubs[n + 4] : &leaves[leaf++];
      big_hubs[n].ports[p].device = dev, big_hubs[n].ports[p].connected = true, big_hubs[n].ports[p].speed = UsbSpeed::High;
    }
  for (int n = 4; n < 8; ++n)
    for (int p = 0; p < 8; ++p) big_hubs[n].ports[p].device = &leaves[leaf++], big_hubs[n].ports[p].connected = true, big_hubs[n].ports[p].speed = UsbSpeed::High;
  full.tree.settle();
  int enumerated = 0;
  for (FakeDevice* c : full.child) enumerated += c != nullptr;
  CHECK(enumerated == int(UsbHubTree::kMaxDevices));
}

int main() {
  test_hub_descriptor();
  test_port_status();
  test_bos();
  test_configuration();
  test_startup_tree();
  test_hotplug();
  test_polling_fallback();
  test_over_current();
  test_super_speed();
  test_bad_hubs();
  if (g_failed) {
    printf("UsbHubTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("UsbHubTest: all passed\n");
  return 0;
}
