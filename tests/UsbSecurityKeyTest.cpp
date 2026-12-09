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

// A security key on USB (src/Hardware/SecurityKey/UsbSecurityKey.cpp) against a fake host controller with the software authenticator of
// tests/SoftSecurityKey.hpp behind it: finding the FIDO interface among a device's interfaces, reports on the interrupt endpoints and as
// SET_REPORT requests, an SSH security key signing through CtapHidDevice over it, an unplug, and report descriptors and configurations
// cut short and with bits wrong.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <map>
#include <vector>
#include "Hardware/SecurityKey/UsbSecurityKey.hpp"
#include "Network/Ssh/SshKey.hpp"
#include "SoftSecurityKey.hpp"

using namespace hardware;
using namespace network;
using filesystem::Status;
using Bytes = std::vector<uint8_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) != 0) return nullptr;
    ++live;
    return p;
  }
  void deallocate(void* p) override { if (p) --live; free(p); }
};

// What real authenticators have (FIDO CTAP 2.1, 11.2.8.2), a keyboard's (a YubiKey's other interface), and a FIDO one written the long way.
static const Bytes kFidoDescriptor = {0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x20, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95,
                                      0x40, 0x81, 0x02, 0x09, 0x21, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0x91, 0x02, 0xC0};
static const Bytes kKeyboardDescriptor = {0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
                                          0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0xC0};
static const Bytes kFidoLongDescriptor = {0xFE, 0x02, 0x00, 0xAA, 0xBB, 0x0B, 0x01, 0x00, 0xD0, 0xF1, 0xA1, 0x01, 0x09, 0x20, 0x75, 0x08, 0x95, 0x40, 0x81, 0x02,
                                          0x09, 0x21, 0x91, 0x02, 0xC0};

struct Interface {
  uint8_t number, cls;
  Bytes descriptor;
  uint8_t in, out;
};

static uint64_t g_slept_ms = 0;
static void fake_sleep(uint32_t ms) { g_slept_ms += ms; }

// A host controller with one device, whose FIDO interface is the software authenticator.
struct FakeHost final : IUsbHostController {
  explicit FakeHost(softkey::Authenticator& a) : key(a) {}
  softkey::HidTransport key;
  Bytes config;
  std::map<uint8_t, Bytes> descriptors;
  uint8_t fido_interface = 0xFF, fido_in = 0, fido_out = 0;
  bool present = true, out_endpoint_works = true, set_report_works = true, short_reports = false;
  uint32_t generation = 1, configured = 0, interrupt_outs = 0, set_reports = 0, in_started = 0, out_started = 0;

  const char* name() const override { return "fake host"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  UsbControllerKind kind() const override { return UsbControllerKind::Xhci; }
  uint32_t port_count() const override { return 1; }
  bool port_info(uint32_t, UsbPortInfo* out) const override { out->connected = present; out->speed = UsbSpeed::Full; return true; }
  bool device_descriptor(uint32_t, UsbDeviceDescriptor* out) const override {
    if (!present) return false;
    memset(out, 0, sizeof *out);
    out->length = 18;
    out->descriptor_type = 1;
    out->configuration_count = 1;
    return true;
  }
  bool configuration_descriptor(uint32_t, ByteView buffer, uint16_t* length) const override {
    if (!present || config.size() > buffer.size()) return false;
    for (size_t i = 0; i < config.size(); ++i) buffer[i] = config[i];
    *length = static_cast<uint16_t>(config.size());
    return true;
  }
  bool set_configuration(uint32_t, uint8_t value) override { configured += value == 1; return present && value == 1; }
  bool control_out(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t) override { return present; }
  bool control_in(uint32_t, uint8_t type, uint8_t request, uint16_t value, uint16_t index, ByteView buffer) override {
    if (!present || type != 0x81 || request != 6 || value != 0x2200) return false;
    const auto it = descriptors.find(static_cast<uint8_t>(index));
    if (it == descriptors.end() || buffer.size() > it->second.size()) return false;
    for (size_t i = 0; i < buffer.size(); ++i) buffer[i] = it->second[i];
    return true;
  }
  bool control_out_data(uint32_t, uint8_t type, uint8_t request, uint16_t value, uint16_t index, ConstByteView data) override {
    if (!present || !set_report_works || type != 0x21 || request != 0x09 || value != 0x0200 || index != fido_interface) return false;
    ++set_reports;
    return key.send_report(data);
  }
  bool start_interrupt_in(uint32_t, uint8_t endpoint, uint16_t max_packet, uint8_t) override {
    in_started += endpoint == fido_in && max_packet == 64;
    return present && endpoint == fido_in;
  }
  bool poll_interrupt_in(uint32_t, uint8_t endpoint, ByteView buffer, uint16_t* length) override {
    if (!present || endpoint != fido_in || in_started == 0 || buffer.size() < 64) return false;
    uint8_t report[64];
    if (key.receive_report(ByteView(report, 64), 0) != Status::Ok) return false;
    for (size_t i = 0; i < 64; ++i) buffer[i] = report[i];
    *length = short_reports ? 63 : 64;
    return true;
  }
  bool start_interrupt_out(uint32_t, uint8_t endpoint, uint16_t, uint8_t) override {
    out_started += endpoint == fido_out;
    return present && out_endpoint_works && endpoint == fido_out && fido_out != 0;
  }
  bool interrupt_out(uint32_t, uint8_t endpoint, ConstByteView data) override {
    if (!present || endpoint != fido_out || fido_out == 0) return false;
    ++interrupt_outs;
    return key.send_report(data);
  }
  bool start_bulk_endpoint(uint32_t, uint8_t, uint16_t) override { return false; }
  bool bulk_transfer(uint32_t, uint8_t, ByteView, uint32_t*) override { return false; }
  bool reset_bulk_endpoint(uint32_t, uint8_t) override { return false; }
  uint32_t port_generation(uint32_t) const override { return generation; }

  void plug(const std::vector<Interface>& interfaces) {
    config = {9, 2, 0, 0, static_cast<uint8_t>(interfaces.size()), 1, 0, 0x80, 50};
    descriptors.clear();
    fido_interface = 0xFF;
    fido_in = fido_out = 0;
    for (const Interface& i : interfaces) {
      const Bytes d = {9, 4, i.number, 0, static_cast<uint8_t>((i.in ? 1 : 0) + (i.out ? 1 : 0)), i.cls, 0, 0, 0};
      config.insert(config.end(), d.begin(), d.end());
      if (i.cls == 3) {
        const uint16_t n = static_cast<uint16_t>(i.descriptor.size());
        const Bytes h = {9, 0x21, 0x11, 0x01, 0, 1, 0x22, static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8)};
        config.insert(config.end(), h.begin(), h.end());
        descriptors[i.number] = i.descriptor;
        if (i.descriptor == kFidoDescriptor || i.descriptor == kFidoLongDescriptor) {
          fido_interface = i.number;
          fido_in = i.in;
          fido_out = i.out;
        }
      }
      if (i.in) { const Bytes e = {7, 5, i.in, 3, 64, 0, 5}; config.insert(config.end(), e.begin(), e.end()); }
      if (i.out) { const Bytes e = {7, 5, i.out, 3, 64, 0, 5}; config.insert(config.end(), e.begin(), e.end()); }
    }
    config[2] = static_cast<uint8_t>(config.size());
    config[3] = static_cast<uint8_t>(config.size() >> 8);
    present = true;
    ++generation;
  }
  void unplug() { present = false; ++generation; }
};

static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }

static void test_descriptors() {
  CHECK(is_fido_report_descriptor(view(kFidoDescriptor)) && is_fido_report_descriptor(view(kFidoLongDescriptor)));
  CHECK(!is_fido_report_descriptor(view(kKeyboardDescriptor)) && !is_fido_report_descriptor(ConstByteView()));
  // Cut short it is not one (until the collection item is whole); with a bit wrong it is one or not, and nothing is read past the end.
  for (size_t n = 0; n < kFidoDescriptor.size(); ++n) CHECK(is_fido_report_descriptor(ConstByteView(kFidoDescriptor.data(), n)) == (n >= 7));
  for (size_t n = 0; n < kFidoLongDescriptor.size(); ++n) CHECK(is_fido_report_descriptor(ConstByteView(kFidoLongDescriptor.data(), n)) == (n >= 12));
  int still = 0;
  for (const Bytes* descriptor : {&kFidoDescriptor, &kFidoLongDescriptor}) {
    for (size_t at = 0; at < descriptor->size() * 8; ++at) {
      Bytes flipped = *descriptor;
      flipped[at / 8] ^= static_cast<uint8_t>(1u << (at % 8));
      const Bytes exact(flipped.begin(), flipped.end());   // (its own allocation: a read past the end is seen by the address sanitizer)
      const bool fido = is_fido_report_descriptor(view(exact));
      still += fido;
      if (at / 8 < 7 && descriptor == &kFidoDescriptor) CHECK(!fido || (at / 8 == 6 && (at % 8) >= 2) || at / 8 == 3 || at / 8 == 5);
    }
  }
  CHECK(still > 100);   // (the bits behind the collection do not matter)
  // Another page with the same usage, the page with another usage, a physical collection.
  CHECK(!is_fido_report_descriptor(view(Bytes{0x06, 0xD1, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0xC0})));
  CHECK(!is_fido_report_descriptor(view(Bytes{0x06, 0xD0, 0xF1, 0x09, 0x02, 0xA1, 0x01, 0xC0})));
  CHECK(!is_fido_report_descriptor(view(Bytes{0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x00, 0xC0})));
  CHECK(!is_fido_report_descriptor(view(Bytes{0xFE, 0xFF, 0x00, 0x01})));   // a long item that runs past the end
}

static void test_usb_key() {
  TestAllocator a;
  softkey::Authenticator chip;
  softkey::Bytes ed_handle = {'T', 'C', 'O', 'S'}, ec_handle = {'T', 'C', 'O', 'S'};
  uint8_t ed_private[32], ec_private[32], ed_public[32], ec_public[65];
  for (int i = 0; i < 32; ++i) {
    ed_private[i] = static_cast<uint8_t>(0x40 + i);
    ec_private[i] = static_cast<uint8_t>(0x11 + 3 * i);
  }
  ed_handle.insert(ed_handle.end(), ed_private, ed_private + 32);
  ec_handle.insert(ec_handle.end(), ec_private, ec_private + 32);
  chip.enroll(ed_handle, true);
  chip.enroll(ec_handle, false);
  crypto::ed25519_public_key(ed_private, ed_public);
  CHECK(crypto::ec_public_key(crypto::EcCurve::P256, ec_private, ec_public));

  // What the authenticator signed, checked with the public keys.
  const auto good = [&](bool ed, const uint8_t digest[32], const SecurityKeyAssertion& s) {
    uint8_t message[69];
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(reinterpret_cast<const uint8_t*>("ssh:"), 4), message);
    message[32] = s.flags;
    for (int i = 0; i < 4; ++i) message[33 + i] = static_cast<uint8_t>(s.counter >> (24 - 8 * i));
    memcpy(message + 37, digest, 32);
    if (ed) return crypto::ed25519_verify(ed_public, ConstByteView(message, 69), s.signature);
    uint8_t hashed[32];
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(message, 69), hashed);
    return crypto::ecdsa_verify(crypto::EcCurve::P256, ConstByteView(ec_public, 65), hashed, 32, ConstByteView(s.signature, 32), ConstByteView(s.signature + 32, 32));
  };
  uint8_t digest[32];
  for (int i = 0; i < 32; ++i) digest[i] = static_cast<uint8_t>(200 - i);

  {   // a YubiKey's shape: a keyboard interface, then the FIDO one with both interrupt endpoints
    FakeHost host(chip);
    host.plug({{0, 3, kKeyboardDescriptor, 0x81, 0}, {1, 3, kFidoDescriptor, 0x82, 0x02}, {2, 0x0B, {}, 0x83, 0x03}});
    UsbSecurityKeyChannel channel;
    CHECK(find_usb_security_key(host, 0, &channel));
    CHECK(channel.interface_number == 1 && channel.in_endpoint == 0x82 && channel.out_endpoint == 0x02 && channel.configuration == 1 && channel.in_max_packet == 64 &&
          channel.in_interval == 5);
    UsbSecurityKeyTransport usb(host, 0, channel, fake_sleep);
    uint8_t report[64] = {};
    CHECK(!usb.send_report(ConstByteView(report, 64)) && usb.receive_report(ByteView(report, 64), 10) == Status::NoMedia);   // not started yet
    CHECK(usb.initialize() && usb.present() && host.in_started == 1 && host.out_started == 1);
    CHECK(!usb.send_report(ConstByteView(report, 63)) && usb.receive_report(ByteView(report, 63), 0) == Status::InvalidArgument);
    g_slept_ms = 0;
    CHECK(usb.receive_report(ByteView(report, 64), 50) == Status::Busy && g_slept_ms == 50);   // nothing to hear yet
    CHECK(usb.receive_report(ByteView(report, 64), 0) == Status::Busy && g_slept_ms == 50);

    CtapHidDevice device(a, usb, 99);
    SecurityKeyAssertion assertion;
    chip.touch_after = 2;
    CHECK(device.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(ed_handle), digest, 1, &assertion) == Status::Ok);
    CHECK(assertion.flags == 1 && assertion.counter == 42 && good(true, digest, assertion));
    CHECK(device.get_assertion(SecurityKeyAlgorithm::EcdsaP256, "ssh:", view(ec_handle), digest, 1, &assertion) == Status::Ok);
    CHECK(assertion.flags == 1 && assertion.counter == 43 && good(false, digest, assertion));
    CHECK(host.interrupt_outs >= 3 && host.set_reports == 0 && host.key.inits == 1);
    digest[0] ^= 1;
    CHECK(!good(false, digest, assertion));
    digest[0] ^= 1;
    // Reports of the wrong size from the device.
    host.short_reports = true;
    CHECK(device.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(ed_handle), digest, 1, &assertion) == Status::IoError);
    host.short_reports = false;
    uint8_t drain[64];
    while (usb.receive_report(ByteView(drain, 64), 0) == Status::Ok) {}
    CHECK(device.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(ed_handle), digest, 1, &assertion) == Status::Ok && good(true, digest, assertion));
    // Pulled out: said so, and a device put back into the port is another one.
    host.unplug();
    CHECK(!usb.present() && !usb.send_report(ConstByteView(report, 64)) && usb.receive_report(ByteView(report, 64), 100) == Status::NoMedia);
    CHECK(device.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(ed_handle), digest, 1, &assertion) == Status::NoMedia);
    host.plug({{0, 3, kFidoDescriptor, 0x81, 0x01}});
    CHECK(!usb.present() && device.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(ed_handle), digest, 1, &assertion) == Status::NoMedia);
    UsbSecurityKeyChannel again;
    CHECK(find_usb_security_key(host, 0, &again) && again.interface_number == 0 && again.in_endpoint == 0x81);
    UsbSecurityKeyTransport usb2(host, 0, again, fake_sleep);
    CtapHidDevice device2(a, usb2, 100);
    CHECK(usb2.initialize() && device2.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(ed_handle), digest, 1, &assertion) == Status::Ok && good(true, digest, assertion));
  }
  {   // an authenticator with no OUT endpoint, and a host that cannot drive the one there is: SET_REPORT on the control pipe
    for (int variant = 0; variant < 2; ++variant) {
      FakeHost host(chip);
      host.plug({{0, 3, kFidoLongDescriptor, 0x81, static_cast<uint8_t>(variant ? 0x01 : 0)}});
      host.out_endpoint_works = false;
      UsbSecurityKeyChannel channel;
      CHECK(find_usb_security_key(host, 0, &channel) && (channel.out_endpoint != 0) == (variant == 1));
      UsbSecurityKeyTransport usb(host, 0, channel, fake_sleep);
      CtapHidDevice device(a, usb, 5);
      SecurityKeyAssertion assertion;
      CHECK(usb.initialize());
      CHECK(device.get_assertion(SecurityKeyAlgorithm::EcdsaP256, "ssh:", view(ec_handle), digest, 1, &assertion) == Status::Ok && good(false, digest, assertion));
      CHECK(host.set_reports >= 2 && host.interrupt_outs == 0);
      host.set_report_works = false;   // (a report that cannot be sent: the device counts as gone)
      CHECK(device.get_assertion(SecurityKeyAlgorithm::EcdsaP256, "ssh:", view(ec_handle), digest, 1, &assertion) == Status::NoMedia);
    }
  }
  {   // an SSH key that signs through it
    FakeHost host(chip);
    host.plug({{0, 3, kFidoDescriptor, 0x81, 0x01}});
    UsbSecurityKeyChannel channel;
    CHECK(find_usb_security_key(host, 0, &channel));
    UsbSecurityKeyTransport usb(host, 0, channel, fake_sleep);
    CHECK(usb.initialize());
    CtapHidDevice device(a, usb, 6);
    // The agent's form of an sk-ssh-ed25519@openssh.com key: type, public key, application, flags, handle, reserved.
    Bytes wire;
    const auto put = [&](const void* p, size_t n) {
      for (int i = 0; i < 4; ++i) wire.push_back(static_cast<uint8_t>(n >> (24 - 8 * i)));
      wire.insert(wire.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
    };
    put("sk-ssh-ed25519@openssh.com", 26);
    put(ed_public, 32);
    put("ssh:", 4);
    wire.push_back(1);
    put(ed_handle.data(), ed_handle.size());
    put("", 0);
    ByteReader in(view(wire));
    SharedPointer<SshPrivateKey> key;
    CHECK(SshPrivateKey::parse_agent(in, a, &key) == Status::Ok && key);
    if (key) {
      softkey::Random random;
      ByteBuffer signature(a), blob(a);
      const uint8_t data[5] = {1, 2, 3, 4, 5};
      CHECK(key->try_sign("sk-ssh-ed25519@openssh.com", ConstByteView(data, 5), random, &signature) == Status::Unsupported);   // no authenticator known
      key->set_security_key_device(&device);
      CHECK(key->try_sign("sk-ssh-ed25519@openssh.com", ConstByteView(data, 5), random, &signature) == Status::Ok);
      CHECK(key->plain_public_blob(&blob) && ssh_signature_valid(blob.view(), signature.view(), ConstByteView(data, 5)));
      CHECK(!ssh_signature_valid(blob.view(), signature.view(), ConstByteView(data, 4)));
      host.unplug();
      CHECK(key->try_sign("sk-ssh-ed25519@openssh.com", ConstByteView(data, 5), random, &signature) == Status::Unsupported);
    }
  }
  {   // devices that are no security key, and configurations cut short or with a bit wrong: found or not, never read past their end
    FakeHost host(chip);
    UsbSecurityKeyChannel channel;
    host.plug({{0, 3, kKeyboardDescriptor, 0x81, 0}, {1, 8, {}, 0x82, 0x02}});
    CHECK(!find_usb_security_key(host, 0, &channel));
    host.plug({{0, 3, kFidoDescriptor, 0, 0x01}});   // no IN endpoint
    CHECK(!find_usb_security_key(host, 0, &channel));
    host.plug({});
    CHECK(!find_usb_security_key(host, 0, &channel));
    host.unplug();
    CHECK(!find_usb_security_key(host, 0, &channel));
    host.plug({{0, 3, kKeyboardDescriptor, 0x81, 0}, {1, 3, kFidoDescriptor, 0x82, 0x02}});
    const Bytes whole = host.config;
    int found = 0;
    for (size_t n = 0; n < whole.size(); ++n) {
      host.config.assign(whole.begin(), whole.begin() + n);
      found += find_usb_security_key(host, 0, &channel);
    }
    CHECK(found > 0 && found < 20);   // (only once the FIDO interface's IN endpoint is whole)
    for (size_t at = 0; at < whole.size() * 8; ++at) {
      host.config = whole;
      host.config[at / 8] ^= static_cast<uint8_t>(1u << (at % 8));
      UsbSecurityKeyChannel c;
      if (find_usb_security_key(host, 0, &c)) CHECK(c.in_endpoint != 0);
    }
  }
  CHECK(a.live == 0);
}

struct FakeBus final : IUsbBus {
  std::vector<IUsbHostController*> hosts;
  const char* name() const override { return "fake usb"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return static_cast<uint32_t>(hosts.size()); }
  uint32_t controller_count() const override { return static_cast<uint32_t>(hosts.size()); }
  UsbControllerKind controller_kind(uint32_t) const override { return UsbControllerKind::Xhci; }
  uint32_t port_count(uint32_t c) const override { return hosts[c]->port_count(); }
  bool port_info(uint32_t c, uint32_t p, UsbPortInfo* out) const override { return hosts[c]->port_info(p, out); }
  bool device_descriptor(uint32_t c, uint32_t p, UsbDeviceDescriptor* out) const override { return hosts[c]->device_descriptor(p, out); }
  IUsbHostController* host_controller(uint32_t c) override { return c < hosts.size() ? hosts[c] : nullptr; }
};

// Several authenticators on the bus: the one that knows the key signs, whichever port it is in.
static void test_usb_keys_on_a_bus() {
  TestAllocator a;
  softkey::Authenticator first, second;
  softkey::Bytes handle_a = {'T', 'C', 'O', 'S'}, handle_b = {'T', 'C', 'O', 'S'}, handle_c = {'T', 'C', 'O', 'S'};
  for (int i = 0; i < 32; ++i) {
    handle_a.push_back(static_cast<uint8_t>(1 + i));
    handle_b.push_back(static_cast<uint8_t>(101 + i));
    handle_c.push_back(static_cast<uint8_t>(201 - i));
  }
  first.enroll(handle_a, true);
  second.enroll(handle_b, true);
  uint8_t public_b[32], digest[32] = {9, 9, 9};
  crypto::ed25519_public_key(handle_b.data() + 4, public_b);
  softkey::Authenticator none;
  FakeHost keyboard(none), host_a(first), host_b(second);
  keyboard.plug({{0, 3, kKeyboardDescriptor, 0x81, 0}});
  host_a.plug({{0, 3, kFidoDescriptor, 0x81, 0x01}});
  host_b.plug({{0, 3, kKeyboardDescriptor, 0x81, 0}, {1, 3, kFidoDescriptor, 0x82, 0x02}});
  FakeBus bus;
  UsbSecurityKeys keys(a, bus, fake_sleep);
  SecurityKeyAssertion assertion;
  CHECK(keys.count() == 0 && keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::NoMedia);
  bus.hosts = {&keyboard};
  CHECK(keys.count() == 0 && keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::NoMedia);
  bus.hosts = {&keyboard, &host_a, &host_b};
  CHECK(keys.count() == 2);
  CHECK(keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::Ok);
  CHECK(first.signatures == 0 && second.signatures == 1 && assertion.flags == 1 && assertion.counter == 42);
  uint8_t message[69];
  crypto::hash(crypto::HashKind::Sha256, ConstByteView(reinterpret_cast<const uint8_t*>("ssh:"), 4), message);
  message[32] = assertion.flags;
  for (int i = 0; i < 4; ++i) message[33 + i] = static_cast<uint8_t>(assertion.counter >> (24 - 8 * i));
  memcpy(message + 37, digest, 32);
  CHECK(crypto::ed25519_verify(public_b, ConstByteView(message, 69), assertion.signature));
  CHECK(keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_a), digest, 1, &assertion) == Status::Ok && first.signatures == 1 && second.signatures == 1);
  // A key none of them knows; then the one that knows it is pulled out.
  CHECK(keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_c), digest, 1, &assertion) == Status::AccessDenied);
  host_b.unplug();
  CHECK(keys.count() == 1 && keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::AccessDenied);
  host_a.unplug();
  CHECK(keys.count() == 0 && keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::NoMedia);
  host_b.plug({{0, 3, kFidoDescriptor, 0x81, 0}});
  CHECK(keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::Ok && second.signatures == 2);
  // Nobody touches it.
  second.touch_after = -1;
  keys.set_timeouts(800, 300);
  CHECK(keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::AccessDenied && host_b.key.cancels == 1);
  second.touch_after = 0;
  CHECK(keys.get_assertion(SecurityKeyAlgorithm::Ed25519, "ssh:", view(handle_b), digest, 1, &assertion) == Status::Ok);
  CHECK(a.live == 0);
}

int main() {
  test_descriptors();
  test_usb_key();
  test_usb_keys_on_a_bus();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("USB security key tests passed\n");
  return 0;
}
