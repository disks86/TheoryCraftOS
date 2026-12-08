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

// Host-side tests for Valve's controllers (src/Hardware/GameController/Valve): the 2015 Steam Controller's, the Steam Deck's and the 2026
// controller's reports and commands, Bluetooth LE segments, the report descriptor checks, and the USB driver against a fake host (the wired
// controller, the Deck, the 2015 receiver, the 2026 "Puck"), lizard mode following the game controller service's "in use", and the motors.
// Decoders get truncated and bit-flipped reports too.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <map>
#include <vector>
#include "Hardware/GameController/Bluetooth/BluetoothGamepad.hpp"
#include "Hardware/GameController/GameControllerCatalog.hpp"
#include "Hardware/GameController/GameControllerService.hpp"
#include "Hardware/GameController/Valve/SteamProtocol.hpp"
#include "Hardware/GameController/Valve/UsbSteamController.hpp"

using namespace hardware;
using namespace hardware::gamepad;
typedef std::vector<uint8_t> Bytes;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return aligned_alloc(64, (size + 63) / 64 * 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    if (alignment < 64) alignment = 64;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0, g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static void put16(Bytes& r, size_t at, int v) { r[at] = static_cast<uint8_t>(v); r[at + 1] = static_cast<uint8_t>(v >> 8); }

// --- Report descriptors --------------------------------------------------------------------------------------------------------------
static const Bytes kVendorDescriptor = {0x06, 0x00, 0xFF, 0x09, 0x01, 0xA1, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08,
                                        0x95, 0x40, 0x09, 0x01, 0x81, 0x02, 0x95, 0x40, 0x09, 0x01, 0xB1, 0x02, 0xC0};
static const Bytes kKeyboardDescriptor = {0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
                                          0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05,
                                          0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x03, 0xC0};
static const Bytes kMouseDescriptor = {0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03,
                                       0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0xC0, 0xC0};
// The 2026 receiver's pogo-pin interface: a feature report too, but its collection's usage is 0xFF000002.
static const Bytes kPogoDescriptor = {0x06, 0x00, 0xFF, 0x09, 0x02, 0xA1, 0x01, 0x75, 0x08, 0x95, 0x10, 0x09, 0x01, 0xB1, 0x02, 0xC0};
// The 2026 controller's: report ids, a long item on the way (skipped), a 4-byte usage (0xFF000001).
static const Bytes kIbexDescriptor = {0xFE, 0x02, 0x00, 0xAA, 0xBB, 0x0B, 0x01, 0x00, 0x00, 0xFF, 0xA1, 0x01, 0x85, 0x42, 0x75, 0x08,
                                      0x95, 0x35, 0x09, 0x01, 0x81, 0x02, 0x85, 0x01, 0x95, 0x3F, 0x09, 0x01, 0xB1, 0x02, 0xC0};

// --- A fake USB host -----------------------------------------------------------------------------------------------------------------
struct Interface {
  uint8_t number, cls, subclass, protocol;
  Bytes descriptor;
  uint8_t in, out;
};

static Bytes make_config(const std::vector<Interface>& interfaces) {
  Bytes c = {9, 2, 0, 0, static_cast<uint8_t>(interfaces.size()), 1, 0, 0x80, 50};
  for (const Interface& i : interfaces) {
    const uint8_t endpoints = static_cast<uint8_t>((i.in ? 1 : 0) + (i.out ? 1 : 0));
    Bytes d = {9, 4, i.number, 0, endpoints, i.cls, i.subclass, i.protocol, 0};
    c.insert(c.end(), d.begin(), d.end());
    if (i.cls == 3) {
      const uint16_t n = static_cast<uint16_t>(i.descriptor.size());
      Bytes h = {9, 0x21, 0x11, 0x01, 0, 1, 0x22, static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8)};
      c.insert(c.end(), h.begin(), h.end());
    }
    if (i.in) { Bytes e = {7, 5, i.in, 3, 64, 0, 1}; c.insert(c.end(), e.begin(), e.end()); }
    if (i.out) { Bytes e = {7, 5, i.out, 3, 64, 0, 1}; c.insert(c.end(), e.begin(), e.end()); }
  }
  c[2] = static_cast<uint8_t>(c.size());
  c[3] = static_cast<uint8_t>(c.size() >> 8);
  return c;
}

struct SetReport {
  uint16_t value, index;
  Bytes data;
};

struct FakeHost final : IUsbHostController {
  uint16_t vendor = 0, product = 0;
  Bytes config;
  std::map<uint8_t, Bytes> descriptors;           // report descriptor by interface
  std::map<uint8_t, std::deque<Bytes>> input;     // interrupt IN by endpoint
  std::map<uint8_t, std::deque<Bytes>> replies;   // GET_REPORT answers by interface
  std::vector<SetReport> set_reports;
  std::vector<Bytes> interrupt_sent;
  bool present = true;
  uint32_t generation = 1, configured = 0, stalls = 0;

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
    out->vendor_id = vendor;
    out->product_id = product;
    out->configuration_count = 1;
    return true;
  }
  bool configuration_descriptor(uint32_t, ByteView buffer, uint16_t* length) const override {
    if (!present || config.size() > buffer.size()) return false;
    for (size_t i = 0; i < config.size(); ++i) buffer[i] = config[i];
    *length = static_cast<uint16_t>(config.size());
    return true;
  }
  bool set_configuration(uint32_t, uint8_t) override { ++configured; return present; }
  bool control_out(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t) override { return present; }
  bool control_in(uint32_t, uint8_t type, uint8_t request, uint16_t value, uint16_t index, ByteView buffer) override {
    if (!present) return false;
    if (type == 0x81 && request == 6 && value == 0x2200) {
      auto it = descriptors.find(static_cast<uint8_t>(index));
      if (it == descriptors.end()) return false;
      for (size_t i = 0; i < buffer.size() && i < it->second.size(); ++i) buffer[i] = it->second[i];
      return true;
    }
    if (type == 0xA1 && request == 1 && (value >> 8) == 3) {
      std::deque<Bytes>& q = replies[static_cast<uint8_t>(index)];
      if (q.empty()) return false;
      buffer.fill(0);
      for (size_t i = 0; i < buffer.size() && i < q.front().size(); ++i) buffer[i] = q.front()[i];
      q.pop_front();
      return true;
    }
    return false;
  }
  bool control_out_data(uint32_t, uint8_t type, uint8_t request, uint16_t value, uint16_t index, ConstByteView data) override {
    if (!present || type != 0x21 || request != 0x09) return false;
    if (stalls) { --stalls; return false; }
    set_reports.push_back({value, index, Bytes(data.data(), data.data() + data.size())});
    return true;
  }
  bool start_interrupt_in(uint32_t, uint8_t, uint16_t, uint8_t) override { return present; }
  bool poll_interrupt_in(uint32_t, uint8_t endpoint, ByteView buffer, uint16_t* length) override {
    std::deque<Bytes>& q = input[endpoint];
    if (!present || q.empty()) return false;
    const Bytes b = q.front();
    q.pop_front();
    for (size_t i = 0; i < b.size() && i < buffer.size(); ++i) buffer[i] = b[i];
    *length = static_cast<uint16_t>(b.size());
    return true;
  }
  bool start_interrupt_out(uint32_t, uint8_t, uint16_t, uint8_t) override { return present; }
  bool interrupt_out(uint32_t, uint8_t, ConstByteView data) override {
    if (!present) return false;
    interrupt_sent.push_back(Bytes(data.data(), data.data() + data.size()));
    return true;
  }
  bool start_bulk_endpoint(uint32_t, uint8_t, uint16_t) override { return false; }
  bool bulk_transfer(uint32_t, uint8_t, ByteView, uint32_t*) override { return false; }
  bool reset_bulk_endpoint(uint32_t, uint8_t) override { return false; }
  uint32_t port_generation(uint32_t) const override { return generation; }

  void plug(uint16_t v, uint16_t p, const std::vector<Interface>& interfaces) {
    vendor = v;
    product = p;
    config = make_config(interfaces);
    descriptors.clear();
    for (const Interface& i : interfaces)
      if (i.cls == 3) descriptors[i.number] = i.descriptor;
    present = true;
    ++generation;
  }
  void unplug() { present = false; ++generation; }
  // The messages sent as feature reports to an interface, in order (the report id dropped when there is one).
  std::vector<Bytes> features(uint8_t interface) const {
    std::vector<Bytes> r;
    for (const SetReport& s : set_reports)
      if ((s.value >> 8) == 3 && s.index == interface) r.push_back((s.value & 0xFF) ? Bytes(s.data.begin() + 1, s.data.end()) : s.data);
    return r;
  }
};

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

// The devices as Linux's hid-steam describes them.
static std::vector<Interface> wired_2015() {
  return {{0, 3, 1, 2, kMouseDescriptor, 0x81, 0}, {1, 3, 1, 1, kKeyboardDescriptor, 0x82, 0}, {2, 3, 0, 0, kVendorDescriptor, 0x83, 0}};
}
static std::vector<Interface> receiver_2015() {
  return {{0, 3, 1, 1, kKeyboardDescriptor, 0x81, 0}, {1, 3, 0, 0, kVendorDescriptor, 0x82, 0}, {2, 3, 0, 0, kVendorDescriptor, 0x83, 0},
          {3, 3, 0, 0, kVendorDescriptor, 0x84, 0}, {4, 3, 0, 0, kVendorDescriptor, 0x85, 0}};
}
static std::vector<Interface> deck() {
  return {{0, 3, 1, 2, kMouseDescriptor, 0x81, 0}, {1, 3, 1, 1, kKeyboardDescriptor, 0x82, 0}, {2, 3, 0, 0, kVendorDescriptor, 0x83, 0},
          {3, 0xFF, 0, 0, {}, 0x84, 0}};
}
static std::vector<Interface> puck() {
  return {{0, 0xFF, 0, 0, {}, 0x81, 0}, {1, 0xFF, 0, 0, {}, 0x82, 0}, {2, 3, 0, 0, kIbexDescriptor, 0x83, 0},
          {3, 3, 0, 0, kIbexDescriptor, 0x84, 0}, {4, 3, 0, 0, kIbexDescriptor, 0x85, 0}, {5, 3, 0, 0, kIbexDescriptor, 0x86, 0},
          {6, 3, 0, 0, kPogoDescriptor, 0x87, 0}};
}

// --- Reports -------------------------------------------------------------------------------------------------------------------------
static Bytes header(uint8_t type) {
  Bytes r(64, 0);
  r[0] = 0x01;
  r[1] = 0x00;
  r[2] = type;
  r[3] = 60;
  return r;
}
static Bytes sc_state(uint32_t buttons, uint8_t lt, uint8_t rt, int x, int y, int rx, int ry) {
  Bytes r = header(steam::kMessageState);
  r[4] = 7;
  r[8] = static_cast<uint8_t>(buttons);
  r[9] = static_cast<uint8_t>(buttons >> 8);
  r[10] = static_cast<uint8_t>(buttons >> 16);
  r[11] = lt;
  r[12] = rt;
  put16(r, 16, x);
  put16(r, 18, y);
  put16(r, 20, rx);
  put16(r, 22, ry);
  put16(r, 28, 100);    // accel x
  put16(r, 34, -200);   // gyro x
  put16(r, 40, 32767);  // orientation w
  put16(r, 62, 2900);   // battery mV
  return r;
}
static Bytes deck_state(uint64_t buttons, int lt, int rt, int lx, int ly, int rx, int ry) {
  Bytes r = header(steam::kMessageDeckState);
  for (int i = 0; i < 8; ++i) r[8 + i] = static_cast<uint8_t>(buttons >> (8 * i));
  put16(r, 16, 1000);   // left pad
  put16(r, 22, -1000);  // right pad y
  put16(r, 24, 16384);  // accel x
  put16(r, 30, 160);    // gyro x
  put16(r, 44, lt);
  put16(r, 46, rt);
  put16(r, 48, lx);
  put16(r, 50, ly);
  put16(r, 52, rx);
  put16(r, 54, ry);
  put16(r, 56, 1234);
  put16(r, 58, 4321);
  return r;
}
static Bytes ibex_state(uint32_t buttons, int lt, int rt, int lx, int ly) {
  Bytes r(54, 0);
  r[0] = steam::kIbexState;
  r[1] = 9;
  for (int i = 0; i < 4; ++i) r[2 + i] = static_cast<uint8_t>(buttons >> (8 * i));
  put16(r, 6, lt);
  put16(r, 8, rt);
  put16(r, 10, lx);
  put16(r, 12, ly);
  put16(r, 14, 77);
  put16(r, 16, -77);
  put16(r, 18, 500);    // left pad x
  put16(r, 22, 999);    // left pad pressure
  put16(r, 24, -500);   // right pad x
  put16(r, 34, 11);     // accel x
  put16(r, 40, 22);     // gyro x
  put16(r, 46, 33);     // orientation w
  return r;
}
static Bytes wireless_event(uint8_t event) { Bytes r = header(steam::kMessageWireless); r[3] = 1; r[4] = event; return r; }

// Truncations and bit flips must never read out of bounds (the sanitizers watch) and a short report must change nothing.
template <class Decode>
static void fuzz(const Bytes& good, Decode&& decode) {
  for (size_t n = 0; n < good.size(); ++n) {
    State s;
    steam::Extended e;
    decode(ConstByteView(good.data(), n), &s, &e);
  }
  srand(1234);
  for (int round = 0; round < 2000; ++round) {
    Bytes r = good;
    const int flips = 1 + rand() % 4;
    for (int f = 0; f < flips; ++f) r[rand() % r.size()] ^= static_cast<uint8_t>(1u << (rand() % 8));
    State s;
    steam::Extended e;
    decode(ConstByteView(r.data(), r.size()), &s, &e);
  }
}

static void test_controller_2015_reports() {
  using namespace steam;
  State s;
  Extended e;
  // A, LB, the Steam button, the right grip, the right pad clicked and touched; the joystick (the left pad is not touched).
  const uint32_t buttons = (1u << 7) | (1u << 3) | (1u << 13) | (1u << 16) | (1u << 18) | (1u << 20);
  Decoded d = decode_controller(ConstByteView(sc_state(buttons, 10, 255, 1000, -2000, 300, 400).data(), 64), &s, &e);
  CHECK(d.message == Message::State);
  CHECK(s.buttons == (kSouth | kLeftShoulder | kGuide | kPaddle2 | kRightStick));
  CHECK(s.left_trigger == 10 && s.right_trigger == 255 && e.right_trigger == 32767 && e.left_trigger == ((10 << 7) | 5));
  CHECK(s.left_x == 1000 && s.left_y == -2000 && e.left_pad_x == 0 && !e.left_pad_touched);
  CHECK(e.right_pad_touched && e.right_pad_clicked && s.right_x == 300 && s.right_y == 400);
  CHECK(e.sequence == 7 && e.accel[0] == 100 && e.gyro[0] == -200 && e.orientation[0] == 32767 && e.battery_millivolts == 2900);
  // The left pad touched: those bytes are the pad's now, and the stick reads centred (unless both are in use).
  d = decode_controller(ConstByteView(sc_state(1u << 19, 0, 0, 5, 6, 0, 0).data(), 64), &s, &e);
  CHECK(d.message == Message::State && e.left_pad_touched && e.left_pad_x == 5 && e.left_pad_y == 6 && s.left_x == 0 && s.left_y == 0);
  CHECK(s.right_x == 0 && s.right_y == 0);   // (the right pad not touched)
  d = decode_controller(ConstByteView(sc_state((1u << 23), 0, 0, 70, 80, 0, 0).data(), 64), &s, &e);   // both: this report is the stick's
  CHECK(s.left_x == 70 && s.left_y == 80 && e.left_pad_x == 5);
  // The d-pad, View/Menu, the left grip and the joystick's click.
  d = decode_controller(ConstByteView(sc_state(0x0F00 | (1u << 12) | (1u << 14) | (1u << 15) | (1u << 22), 0, 0, 0, 0, 0, 0).data(), 64), &s, &e);
  CHECK(s.buttons == (kDpadUp | kDpadDown | kDpadLeft | kDpadRight | kBack | kStart | kPaddle1 | kLeftStick));
  // The battery (through the receiver) and the wireless events.
  Bytes battery = header(kMessageStatus);
  put16(battery, 12, 2750);
  battery[14] = 63;
  CHECK(decode_controller(ConstByteView(battery.data(), 64), &s, &e).message == Message::Status);
  CHECK(s.battery_kind == BatteryKind::Alkaline && s.battery_percent == 63 && e.battery_millivolts == 2750);
  battery[14] = 200;
  CHECK(decode_controller(ConstByteView(battery.data(), 64), &s, &e).message == Message::Status && s.battery_percent == 100);
  d = decode_controller(ConstByteView(wireless_event(kWirelessConnected).data(), 64), &s, &e);
  CHECK(d.message == Message::Wireless && d.wireless_event == kWirelessConnected);
  // Wrong version, short, unknown type.
  Bytes bad = sc_state(0, 0, 0, 0, 0, 0, 0);
  bad[0] = 2;
  CHECK(decode_controller(ConstByteView(bad.data(), 64), &s, &e).message == Message::None);
  const State before = s;
  CHECK(decode_controller(ConstByteView(sc_state(0xFFFFFF, 1, 1, 1, 1, 1, 1).data(), 47), &s, &e).message == Message::None);
  CHECK(s.buttons == before.buttons && s.left_trigger == before.left_trigger);
  CHECK(decode_controller(ConstByteView(header(0x02).data(), 64), &s, &e).message == Message::Other);
  fuzz(sc_state(buttons, 1, 2, 3, 4, 5, 6), [](ConstByteView r, State* s, Extended* e) { (void)decode_controller(r, s, e); });
  fuzz(battery, [](ConstByteView r, State* s, Extended* e) { (void)decode_controller(r, s, e); });
}

static void test_deck_reports() {
  using namespace steam;
  State s;
  Extended e;
  const uint64_t buttons = kBitB | kBitY | kBitRightShoulder | kBitLeftGrip | kBitRightGrip | kBitL4 | kBitR4 | kBitQuickAccess |
                           kBitRightStickClick | kBitLeftStickClick | kBitLeftStickTouch | kBitSteam | kBitDpadLeft;
  Decoded d = decode_deck(ConstByteView(deck_state(buttons, 32767, 128, -32768, 32767, 5, -5).data(), 64), &s, &e);
  CHECK(d.message == Message::State);
  CHECK(s.buttons == (kEast | kNorth | kRightShoulder | kPaddle1 | kPaddle2 | kPaddle3 | kPaddle4 | kMisc | kRightStick | kLeftStick |
                      kGuide | kDpadLeft));
  CHECK(s.left_trigger == 255 && s.right_trigger == 1 && e.left_trigger == 32767 && e.right_trigger == 128);
  CHECK(s.left_x == -32768 && s.left_y == 32767 && s.right_x == 5 && s.right_y == -5);
  CHECK(e.left_pad_x == 1000 && e.right_pad_y == -1000 && e.accel[0] == 16384 && e.gyro[0] == 160);
  CHECK(e.left_pad_pressure == 1234 && e.right_pad_pressure == 4321 && e.left_stick_touched && !e.right_stick_touched);
  CHECK(s.battery_kind == BatteryKind::Wired);
  // A trigger past its range is full, not wrapped.
  CHECK(decode_deck(ConstByteView(deck_state(0, 40000, 0, 0, 0, 0, 0).data(), 64), &s, &e).message == Message::State && s.left_trigger == 255);
  // The 2015 state type is not the Deck's.
  CHECK(decode_deck(ConstByteView(sc_state(0, 0, 0, 0, 0, 0, 0).data(), 64), &s, &e).message == Message::Other);
  CHECK(decode_deck(ConstByteView(deck_state(buttons, 0, 0, 0, 0, 0, 0).data(), 59), &s, &e).message == Message::None);
  fuzz(deck_state(buttons, 1, 2, 3, 4, 5, 6), [](ConstByteView r, State* s, Extended* e) { (void)decode_deck(r, s, e); });
}

static void test_ibex_reports() {
  using namespace steam;
  State s;
  Extended e;
  const uint32_t buttons = kIbexA | kIbexMenu | kIbexView | kIbexSteam | kIbexL5 | kIbexR4 | kIbexDpadUp | kIbexLB | kIbexRB | kIbexL3 |
                           kIbexQuickAccess | kIbexLeftPadTouch | kIbexRightGripTouch;
  Decoded d = decode_ibex(ConstByteView(ibex_state(buttons, 32767, -5, 1200, -1200).data(), 54), &s, &e);
  CHECK(d.message == Message::State);
  CHECK(s.buttons == (kSouth | kStart | kBack | kGuide | kPaddle1 | kPaddle4 | kDpadUp | kLeftShoulder | kRightShoulder | kLeftStick | kMisc));
  CHECK(s.left_trigger == 255 && s.right_trigger == 0 && e.right_trigger == 0);
  CHECK(s.left_x == 1200 && s.left_y == -1200 && s.right_x == 77 && s.right_y == -77);
  CHECK(e.left_pad_touched && e.right_grip_touched && !e.left_grip_touched && e.left_pad_x == 500 && e.left_pad_pressure == 999 && e.right_pad_x == -500);
  CHECK(e.accel[0] == 11 && e.gyro[0] == 22 && e.orientation[0] == 33 && e.sequence == 9);
  // The compact report (no orientation) is 46 bytes; the timed one has its pads two bytes on.
  Bytes compact = ibex_state(kIbexB, 0, 0, 0, 0);
  compact[0] = kIbexStateCompact;
  e.orientation[0] = 1;
  CHECK(decode_ibex(ConstByteView(compact.data(), 46), &s, &e).message == Message::State && s.buttons == kEast && e.orientation[0] == 1);
  Bytes timed = ibex_state(0, 0, 0, 0, 0);
  timed[0] = kIbexStateTimed;
  put16(timed, 20, 321);
  CHECK(decode_ibex(ConstByteView(timed.data(), 46), &s, &e).message == Message::State && e.left_pad_x == 321);
  CHECK(decode_ibex(ConstByteView(ibex_state(0, 0, 0, 0, 0).data(), 53), &s, &e).message == Message::None);
  // Battery and wireless.
  Bytes battery(15, 0);
  battery[0] = kIbexBattery;
  battery[1] = 2;
  battery[2] = 81;
  put16(battery, 3, 3900);
  CHECK(decode_ibex(ConstByteView(battery.data(), 15), &s, &e).message == Message::Status);
  CHECK(s.battery_kind == BatteryKind::Rechargeable && s.battery_percent == 81 && s.charging && e.battery_millivolts == 3900);
  const Bytes w = {kIbexWireless, 2};
  d = decode_ibex(ConstByteView(w.data(), 2), &s, &e);
  CHECK(d.message == Message::Wireless && d.wireless_event == kWirelessConnected);
  fuzz(ibex_state(buttons, 1, 2, 3, 4), [](ConstByteView r, State* s, Extended* e) { (void)decode_ibex(r, s, e); });
  fuzz(battery, [](ConstByteView r, State* s, Extended* e) { (void)decode_ibex(r, s, e); });
}

static void test_commands() {
  using namespace steam;
  uint8_t r[64];
  CHECK(encode_simple(kClearDigitalMappings, ByteView(r)) == 64 && r[0] == 0x81 && r[1] == 0 && r[63] == 0);
  CHECK(encode_simple(0x81, ByteView(r, 63)) == 0);
  // Lizard mode off, as Linux sends it: the 2015 controller's trackpads to "none"; the Deck's lizard setting and watchdog to 0.
  CHECK(encode_lizard_off(Family::Controller2015, ByteView(r)) == 64);
  const uint8_t controller[] = {0x87, 0x06, 0x07, 0x07, 0x00, 0x08, 0x07, 0x00};
  CHECK(memcmp(r, controller, sizeof controller) == 0 && r[8] == 0);
  CHECK(encode_lizard_off(Family::Deck, ByteView(r)) == 64);
  const uint8_t deck[] = {0x87, 0x06, 0x09, 0x00, 0x00, 0x47, 0x00, 0x00};
  CHECK(memcmp(r, deck, sizeof deck) == 0);
  // Haptics and rumble.
  CHECK(encode_haptic_pulse(HapticPad::Left, 0x14D, 0x14D, 0x2D, -30, ByteView(r)) == 64);
  const uint8_t pulse[] = {0x8F, 0x08, 0x01, 0x4D, 0x01, 0x4D, 0x01, 0x2D, 0x00, static_cast<uint8_t>(-24)};
  CHECK(memcmp(r, pulse, sizeof pulse) == 0);
  CHECK(encode_deck_rumble(0x1234, 0xABCD, ByteView(r)) == 64);
  const uint8_t rumble[] = {0xEB, 0x09, 0x00, 0x00, 0x00, 0x34, 0x12, 0xCD, 0xAB, 0x02, 0x00};
  CHECK(memcmp(r, rumble, sizeof rumble) == 0);
  CHECK(encode_ibex_rumble(0x1234, 0xABCD, ByteView(r)) == kIbexRumbleSize);
  const uint8_t ibex_rumble[] = {0x80, 0x00, 0x00, 0x00, 0x34, 0x12, 0x02, 0xCD, 0xAB, 0x00};
  CHECK(memcmp(r, ibex_rumble, sizeof ibex_rumble) == 0);
  CHECK(encode_ibex_pulse(HapticPad::Right, 400, 100, 3, ByteView(r)) == kIbexPulseSize && r[0] == 0x81 && r[1] == 0 && r[2] == 0x90 && r[3] == 1 && r[6] == 3);
  CHECK(encode_ibex_rumble(1, 1, ByteView(r, 9)) == 0);
  // Settings: up to twenty.
  SettingValue many[21];
  for (int i = 0; i < 21; ++i) many[i] = {static_cast<uint8_t>(i), static_cast<uint16_t>(i * 257)};
  CHECK(encode_settings(ArrayView<const SettingValue>(many, 20), ByteView(r)) == 64 && r[1] == 60 && r[59] == 19 && r[61] == static_cast<uint8_t>((19 * 257) >> 8));
  CHECK(encode_settings(ArrayView<const SettingValue>(many, 21), ByteView(r)) == 0);
  CHECK(encode_settings(ArrayView<const SettingValue>(), ByteView(r)) == 0);
  CHECK(encode_led_brightness(150, ByteView(r)) == 64 && r[2] == kSettingLedUserBrightness && r[3] == 100);
  // The 2026 controller's feature report: id first, then the message.
  uint8_t message[64];
  CHECK(encode_lizard_off(Family::Ibex, ByteView(message)) == 64);
  CHECK(encode_ibex_feature(kIbexFeatureController, ConstByteView(message), ByteView(r)) == 64 && r[0] == 1 && r[1] == 0x87 && r[3] == 9 && r[6] == 0x47);
  // The serial number and the receiver's wireless state.
  CHECK(encode_get_string_attribute(kAttributeUnitSerial, ByteView(r)) == 64 && r[0] == 0xAE && r[1] == 0x15 && r[2] == 1);
  Bytes reply(64, 0);
  reply[0] = 0xAE;
  reply[1] = 0x15;
  reply[2] = 1;
  memcpy(&reply[3], "FXAA12345678\x01", 13);
  char serial[16];
  CHECK(decode_string_attribute(ConstByteView(reply.data(), 64), kAttributeUnitSerial, ArrayView<char>(serial)) && strcmp(serial, "FXAA12345678?") == 0);
  char tiny[4];
  CHECK(decode_string_attribute(ConstByteView(reply.data(), 64), kAttributeUnitSerial, ArrayView<char>(tiny)) && strcmp(tiny, "FXA") == 0);
  CHECK(!decode_string_attribute(ConstByteView(reply.data(), 64), kAttributeBoardSerial, ArrayView<char>(serial)) && serial[0] == 0);
  reply[1] = 0xFF;   // (a length past the report: only what is there is read)
  CHECK(decode_string_attribute(ConstByteView(reply.data(), 20), kAttributeUnitSerial, ArrayView<char>(serial)) && strlen(serial) == 13);
  CHECK(!decode_string_attribute(ConstByteView(reply.data(), 2), kAttributeUnitSerial, ArrayView<char>(serial)));
  const uint8_t state_reply[] = {0xB4, 0x01, 0x02};
  bool connected = false;
  CHECK(decode_wireless_state(ConstByteView(state_reply), &connected) && connected);
  const uint8_t bad_state[] = {0xB3, 0x01, 0x02};
  CHECK(!decode_wireless_state(ConstByteView(bad_state), &connected));
  // Report descriptors.
  CHECK(has_feature_report(ConstByteView(kVendorDescriptor.data(), kVendorDescriptor.size())));
  CHECK(!has_feature_report(ConstByteView(kKeyboardDescriptor.data(), kKeyboardDescriptor.size())));
  CHECK(!has_feature_report(ConstByteView(kMouseDescriptor.data(), kMouseDescriptor.size())));
  CHECK(has_feature_report(ConstByteView(kIbexDescriptor.data(), kIbexDescriptor.size())));
  CHECK(is_ibex_pogo_interface(ConstByteView(kPogoDescriptor.data(), kPogoDescriptor.size())));
  CHECK(!is_ibex_pogo_interface(ConstByteView(kVendorDescriptor.data(), kVendorDescriptor.size())));
  CHECK(!is_ibex_pogo_interface(ConstByteView(kIbexDescriptor.data(), kIbexDescriptor.size())));
  // A feature item cut off by the end of the descriptor is not one.
  const uint8_t cut[] = {0x06, 0x00, 0xFF, 0xB2, 0x02};
  CHECK(!has_feature_report(ConstByteView(cut)));
  const uint8_t long_cut[] = {0xFE, 0xFF};
  CHECK(!has_feature_report(ConstByteView(long_cut)));
  for (size_t n = 0; n <= kIbexDescriptor.size(); ++n) {
    (void)has_feature_report(ConstByteView(kIbexDescriptor.data(), n));
    (void)is_ibex_pogo_interface(ConstByteView(kIbexDescriptor.data(), n));
  }
}

static void test_ble() {
  using namespace steam;
  // A state message with every part: the buttons, the triggers, the stick, both pads and the IMU.
  Bytes m;
  const uint32_t mask = kBleButtons | kBleTriggers | kBleStick | kBleLeftPad | kBleRightPad | kBleAccel | kBleGyro | kBleOrientation;
  m.push_back(static_cast<uint8_t>(kBleTypeState | (mask & 0xF0)));
  m.push_back(static_cast<uint8_t>(mask >> 8));
  const uint32_t buttons = (1u << 7) | (1u << 20) | (1u << 13);   // A, the right pad touched, Steam
  m.push_back(static_cast<uint8_t>(buttons));
  m.push_back(static_cast<uint8_t>(buttons >> 8));
  m.push_back(static_cast<uint8_t>(buttons >> 16));
  m.push_back(255);   // LT: past 26000 of 32767, so full
  m.push_back(100);   // RT
  auto push16 = [&](int v) { m.push_back(static_cast<uint8_t>(v)); m.push_back(static_cast<uint8_t>(v >> 8)); };
  push16(111); push16(-222);           // stick
  push16(10); push16(20);              // left pad
  push16(30); push16(40);              // right pad
  push16(1); push16(2); push16(3);     // accel
  push16(4); push16(5); push16(6);     // gyro
  push16(7); push16(8); push16(9); push16(10);   // orientation
  State s;
  Extended e;
  CHECK(decode_ble(ConstByteView(m.data(), m.size()), &s, &e));
  CHECK(s.buttons == (kSouth | kGuide) && s.left_trigger == 255 && s.right_trigger == (((100 << 7) | 100) * 32767 / 26000) >> 7);
  CHECK(s.left_x == 111 && s.left_y == -222 && e.left_pad_x == 10 && e.right_pad_y == 40 && s.right_x == 30 && s.right_y == 40);
  CHECK(e.accel[2] == 3 && e.gyro[0] == 4 && e.orientation[3] == 10);
  // A message with the stick alone leaves the rest as it was.
  const Bytes stick_only = {static_cast<uint8_t>(kBleTypeState | (kBleStick & 0xF0)), 0, 0x05, 0x00, 0x06, 0x00};
  CHECK(decode_ble(ConstByteView(stick_only.data(), stick_only.size()), &s, &e) && s.left_x == 5 && s.left_y == 6 && s.buttons == (kSouth | kGuide));
  CHECK(!decode_ble(ConstByteView(m.data(), m.size() - 1), &s, &e));   // (too short for what its mask says)
  const Bytes status = {kBleTypeStatus, 0};
  CHECK(!decode_ble(ConstByteView(status.data(), 2), &s, &e));
  fuzz(m, [](ConstByteView r, State* s, Extended* e) { (void)decode_ble(r, s, e); });

  // Segments: the message cut into 18-byte pieces with their headers comes back whole.
  uint8_t segments[kBleSegmentSize * kBleMaxSegments];
  const uint32_t n = segment_ble_command(ConstByteView(m.data(), m.size()), ByteView(segments));
  CHECK(n == (m.size() + 17) / 18 && segments[0] == kBleReportId && segments[1] == 0x80 && segments[kBleSegmentSize * (n - 1) + 1] == (0xC0 | (n - 1)));
  BleReassembler reassembler;
  bool done = false;
  for (uint32_t i = 0; i < n; ++i) {
    done = reassembler.add(ConstByteView(segments + i * kBleSegmentSize, kBleSegmentSize));
    CHECK(done == (i + 1 == n));
  }
  CHECK(done && reassembler.message().size() >= m.size() && memcmp(reassembler.message().data(), m.data(), m.size()) == 0);
  // A lost segment drops the message; the next one starts clean. A segment without the data bit is ignored.
  CHECK(!reassembler.add(ConstByteView(segments + kBleSegmentSize, kBleSegmentSize)));
  segments[1] &= 0x7F;
  CHECK(!reassembler.add(ConstByteView(segments, kBleSegmentSize)));
  segments[1] |= 0x80;
  bool again = false;
  for (uint32_t i = 0; i < n; ++i) again = reassembler.add(ConstByteView(segments + i * kBleSegmentSize, kBleSegmentSize));
  CHECK(again);
  // Eight segments without an end are not a message.
  uint8_t endless[kBleSegmentSize] = {kBleReportId};
  for (uint32_t i = 0; i < 8; ++i) {
    endless[1] = static_cast<uint8_t>(0x80 | i);
    CHECK(!reassembler.add(ConstByteView(endless)));
  }
  endless[1] = 0xC0;
  CHECK(reassembler.add(ConstByteView(endless, 2)) && reassembler.message().size() == 0);
  // A 64-byte command is four segments.
  uint8_t command[64];
  (void)encode_lizard_off(Family::Controller2015, ByteView(command));
  CHECK(segment_ble_command(ConstByteView(command), ByteView(segments)) == 4 && segments[2] == 0x87 && segments[3 * kBleSegmentSize + 1] == 0xC3);
  CHECK(segment_ble_command(ConstByteView(command), ByteView(segments, 79)) == 0);
}

// --- The USB driver ------------------------------------------------------------------------------------------------------------------
static Bytes msg(std::initializer_list<uint8_t> head) { Bytes r(64, 0); size_t i = 0; for (uint8_t v : head) r[i++] = v; return r; }
static bool starts(const Bytes& b, std::initializer_list<uint8_t> head) {
  size_t i = 0;
  for (uint8_t v : head) { if (i >= b.size() || b[i] != v) return false; ++i; }
  return true;
}

static void test_usb_wired_2015() {
  FakeHost host;
  host.plug(0x28DE, 0x1102, wired_2015());
  CHECK(steam_usb_device(0x28DE, 0x1102) == SteamUsbDevice::Controller2015 && steam_usb_device(0x28DF, 0x1102) == SteamUsbDevice::None);
  SteamUsbChannel channels[4];
  CHECK(find_steam_channels(host, 0, ArrayView<SteamUsbChannel>(channels)) == 1 && channels[0].interface_number == 2 && channels[0].in_endpoint == 0x83);
  CHECK(steam_claims_interface(host, 0, 2) && !steam_claims_interface(host, 0, 0) && !steam_claims_interface(host, 0, 1));
  CHECK(!GameControllerService::is_game_controller(host, 0));   // (the keyboard and mouse drivers take the rest of the device)
  host.replies[2].push_back(msg({0xAE, 0x0D, 0x01, 'F', 'X', '1', '2'}));
  host.stalls = 1;   // (the firmware stalls the first feature report now and then)
  UsbSteamController pad(host, 0, channels[0], SteamUsbDevice::Controller2015, 0x28DE, 0x1102);
  CHECK(pad.initialize() && pad.connected() && strcmp(pad.serial(), "FX12") == 0 && pad.lizard_mode());
  CHECK(pad.info().protocol == Protocol::SteamController && strcmp(pad.info().name, "Steam Controller") == 0 && (pad.info().capabilities & kCapRumble));
  CHECK(pad.state().battery_kind == BatteryKind::Wired);
  host.input[0x83].push_back(sc_state(1u << 5, 0, 0, 0, 0, 0, 0));
  CHECK(pad.poll() && pad.state().buttons == kEast && !pad.poll());
  // In use: lizard mode off (clear the mappings, then the settings); unused again: back on.
  host.set_reports.clear();
  pad.set_in_use(true);
  std::vector<Bytes> f = host.features(2);
  CHECK(f.size() == 2 && starts(f[0], {0x81}) && starts(f[1], {0x87, 0x06, 0x07, 0x07, 0x00, 0x08, 0x07, 0x00}) && !pad.lizard_mode());
  CHECK(host.set_reports[0].value == 0x0300 && f[0].size() == 64);
  pad.set_in_use(true);   // (already off: nothing sent)
  CHECK(host.features(2).size() == 2);
  pad.set_in_use(false);
  f = host.features(2);
  CHECK(f.size() == 4 && starts(f[2], {0x85}) && starts(f[3], {0x8E}) && pad.lizard_mode());
  // Rumble: haptic pulse trains on the trackpads, renewed while the motor runs, left to end when it stops.
  host.set_reports.clear();
  Output o;
  o.low_frequency = 0xFFFF;
  CHECK(pad.set_output(o));
  f = host.features(2);
  CHECK(f.size() == 1 && starts(f[0], {0x8F, 0x08, 0x01}) && (f[0][3] | (f[0][4] << 8)) == 2000 && (f[0][7] | (f[0][8] << 8)) == 37);
  for (uint32_t i = 0; i < UsbSteamController::kHapticResendPolls; ++i) (void)pad.poll();
  CHECK(host.features(2).size() == 2);
  o.low_frequency = 0;
  o.high_frequency = 0x8000;
  CHECK(pad.set_output(o) && starts(host.features(2).back(), {0x8F, 0x08, 0x00}));
  o.high_frequency = 0;
  const size_t sent = host.features(2).size();
  CHECK(pad.set_output(o) && host.features(2).size() == sent);
  host.unplug();
  CHECK(!pad.present() && !pad.poll() && !pad.set_output(o));
}

static void test_usb_deck() {
  FakeHost host;
  host.plug(0x28DE, 0x1205, deck());
  SteamUsbChannel channels[4];
  CHECK(find_steam_channels(host, 0, ArrayView<SteamUsbChannel>(channels)) == 1 && channels[0].interface_number == 2);
  UsbSteamController pad(host, 0, channels[0], SteamUsbDevice::Deck, 0x28DE, 0x1205);
  CHECK(pad.initialize() && pad.connected() && pad.serial()[0] == 0 && pad.family() == steam::Family::Deck);
  CHECK(pad.info().protocol == Protocol::SteamDeck && strcmp(pad.info().name, "Steam Deck Controller") == 0);
  host.input[0x83].push_back(deck_state(steam::kBitA | steam::kBitQuickAccess, 0, 16384, 0, 0, 0, 0));
  CHECK(pad.poll() && pad.state().buttons == (kSouth | kMisc) && pad.state().right_trigger == 128 && pad.extended().left_pad_x == 1000);
  host.set_reports.clear();
  pad.set_in_use(true);
  std::vector<Bytes> f = host.features(2);
  CHECK(f.size() == 2 && starts(f[0], {0x81}) && starts(f[1], {0x87, 0x06, 0x09, 0x00, 0x00, 0x47, 0x00, 0x00}));
  // Rumble: sent at once, then again every ~50 ms while it runs; a stop is sent once.
  host.set_reports.clear();
  Output o;
  o.low_frequency = 0x4000;
  o.high_frequency = 0x2000;
  CHECK(pad.set_output(o));
  f = host.features(2);
  CHECK(f.size() == 1 && starts(f[0], {0xEB, 0x09, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x20, 0x02, 0x00}));
  for (uint32_t i = 0; i < UsbSteamController::kMotorResendPolls * 3; ++i) (void)pad.poll();
  CHECK(host.features(2).size() == 4);
  o = Output();
  CHECK(pad.set_output(o) && starts(host.features(2).back(), {0xEB, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
  const size_t after_stop = host.features(2).size();
  for (uint32_t i = 0; i < UsbSteamController::kMotorResendPolls * 3; ++i) (void)pad.poll();
  CHECK(host.features(2).size() == after_stop);
  // While in use, lizard mode off is told again every few seconds.
  for (uint32_t i = 0; i < UsbSteamController::kLizardRefreshPolls; ++i) (void)pad.poll();
  CHECK(host.features(2).size() == after_stop + 2 && starts(host.features(2).back(), {0x87, 0x06, 0x09}));
  // Shut down while in use: lizard mode back on for whoever comes next.
  pad.shutdown();
  CHECK(pad.lizard_mode() && starts(host.features(2).back(), {0x8E}));
}

static void test_usb_receiver_2015() {
  FakeHost host;
  host.plug(0x28DE, 0x1142, receiver_2015());
  SteamUsbChannel channels[4];
  CHECK(find_steam_channels(host, 0, ArrayView<SteamUsbChannel>(channels)) == 4 && channels[0].interface_number == 1 && channels[3].interface_number == 4);
  CHECK(!steam_claims_interface(host, 0, 0) && steam_claims_interface(host, 0, 3));
  // Slot 1 has a controller; slot 2 not yet.
  host.replies[1].push_back(msg({0xB4, 0x01, 0x02}));
  host.replies[2].push_back(msg({0xB4, 0x01, 0x01}));
  UsbSteamController first(host, 0, channels[0], SteamUsbDevice::Receiver2015, 0x28DE, 0x1142);
  UsbSteamController second(host, 0, channels[1], SteamUsbDevice::Receiver2015, 0x28DE, 0x1142);
  CHECK(first.initialize() && first.connected() && second.initialize() && !second.connected());
  CHECK(starts(host.features(1).back(), {0xB4}) && starts(host.features(2).back(), {0xB4}));
  CHECK((first.info().capabilities & kCapBattery) != 0);
  // The second controller pairs: lizard mode goes off at once if a program is waiting for it.
  second.set_in_use(true);
  CHECK(host.features(2).size() == 1);   // (not there: nothing sent)
  host.input[0x83].push_back(wireless_event(steam::kWirelessConnected));
  Bytes battery = header(steam::kMessageStatus);
  battery[14] = 40;
  host.input[0x83].push_back(battery);
  host.input[0x83].push_back(sc_state(1u << 6, 0, 0, 0, 0, 0, 0));
  CHECK(second.poll() && second.connected() && second.state().buttons == kWest && second.state().battery_percent == 40);
  CHECK(host.features(2).size() == 3 && starts(host.features(2)[2], {0x87, 0x06, 0x07}));
  // It goes away: disconnected, its state cleared; a state report without the event brings it back.
  host.input[0x83].push_back(wireless_event(steam::kWirelessDisconnected));
  CHECK(second.poll() && !second.connected() && second.state().buttons == 0);
  Output o;
  o.high_frequency = 1;
  CHECK(!second.set_output(o));
  host.input[0x83].push_back(sc_state(1u << 4, 0, 0, 0, 0, 0, 0));
  CHECK(second.poll() && second.connected() && second.state().buttons == kNorth);
  // A receiver that does not answer the question: its slots wait for an event.
  FakeHost silent;
  silent.plug(0x28DE, 0x1142, receiver_2015());
  UsbSteamController waiting(silent, 0, channels[0], SteamUsbDevice::Receiver2015, 0x28DE, 0x1142);
  CHECK(waiting.initialize() && !waiting.connected());
}

static void test_usb_puck() {
  FakeHost host;
  host.plug(0x28DE, 0x1304, puck());
  SteamUsbChannel channels[4];
  CHECK(find_steam_channels(host, 0, ArrayView<SteamUsbChannel>(channels)) == 4 && channels[0].interface_number == 2 && channels[3].interface_number == 5);
  CHECK(steam_claims_interface(host, 0, 6) && steam_claims_interface(host, 0, 2) && !steam_claims_interface(host, 0, 0));   // (the pogo interface too)
  host.replies[2].push_back(msg({0x02, 0xB4, 0x01, 0x02}));   // (report id 2 first: the receiver's)
  UsbSteamController pad(host, 0, channels[0], SteamUsbDevice::IbexReceiver, 0x28DE, 0x1304);
  CHECK(pad.initialize() && pad.connected() && pad.family() == steam::Family::Ibex);
  CHECK(host.set_reports.size() == 1 && host.set_reports[0].value == 0x0302 && host.set_reports[0].data[0] == 2 && host.set_reports[0].data[1] == 0xB4);
  CHECK(strcmp(pad.info().name, "Steam Controller (2026)") == 0 && pad.info().protocol == Protocol::SteamController);
  host.input[0x83].push_back(ibex_state(steam::kIbexX | steam::kIbexR5, 0, 32767, 0, 0));
  CHECK(pad.poll() && pad.state().buttons == (kWest | kPaddle2) && pad.state().right_trigger == 255);
  // Commands to the controller are feature report 1.
  host.set_reports.clear();
  pad.set_in_use(true);
  CHECK(host.set_reports.size() == 2 && host.set_reports[0].value == 0x0301 && starts(host.set_reports[0].data, {0x01, 0x81}) &&
        starts(host.set_reports[1].data, {0x01, 0x87, 0x06, 0x09, 0x00, 0x00, 0x47, 0x00, 0x00}));
  // Rumble: output report 0x80 (SET_REPORT: the interface has no OUT endpoint), renewed while it runs.
  host.set_reports.clear();
  Output o;
  o.low_frequency = 0x100;
  CHECK(pad.set_output(o) && host.set_reports.size() == 1 && host.set_reports[0].value == 0x0280 && starts(host.set_reports[0].data, {0x80, 0, 0, 0, 0x00, 0x01, 0x02}));
  for (uint32_t i = 0; i < UsbSteamController::kMotorResendPolls; ++i) (void)pad.poll();
  CHECK(host.set_reports.size() == 2);
  // Wireless status 0x79 and battery 0x43.
  const Bytes gone = {0x79, 0x01};
  host.input[0x83].push_back(gone);
  CHECK(pad.poll() && !pad.connected());
  const Bytes back = {0x79, 0x02};
  host.input[0x83].push_back(back);
  Bytes battery(15, 0);
  battery[0] = 0x43;
  battery[1] = 1;
  battery[2] = 55;
  host.input[0x83].push_back(battery);
  CHECK(pad.poll() && pad.connected() && pad.state().battery_percent == 55 && !pad.state().charging);
  // The wired 2026 controller: one interface, connected at once; an OUT endpoint carries the rumble.
  FakeHost wired;
  wired.plug(0x28DE, 0x1302, {{0, 3, 0, 0, kIbexDescriptor, 0x81, 0x01}});
  CHECK(find_steam_channels(wired, 0, ArrayView<SteamUsbChannel>(channels)) == 1 && channels[0].out_endpoint == 0x01);
  UsbSteamController cable(wired, 0, channels[0], SteamUsbDevice::Ibex, 0x28DE, 0x1302);
  CHECK(cable.initialize() && cable.connected() && cable.state().battery_kind == BatteryKind::Wired);
  CHECK(cable.set_output(o) && wired.interrupt_sent.size() == 1 && wired.interrupt_sent[0].size() == steam::kIbexRumbleSize && wired.interrupt_sent[0][0] == 0x80);
}

static void test_service() {
  TestAllocator a;
  {
    FakeHost host;
    host.plug(0x28DE, 0x1205, deck());
    FakeBus bus;
    bus.hosts.push_back(&host);
    GameControllerService service(&bus, a);
    CHECK(service.start());
    CHECK(service.count() == 1);
    Info info;
    CHECK(service.info(0, &info) && info.protocol == Protocol::SteamDeck && strcmp(protocol_name(info.protocol), "Steam Deck") == 0);
    CHECK(GameControllerService::claims_interface(host, 0, 2) && !GameControllerService::claims_interface(host, 0, 1));
    // Nobody reads: lizard mode stays on. A program reads: off within a round. It stops reading: on again after ~2 s of rounds.
    host.set_reports.clear();
    for (int i = 0; i < 10; ++i) service.step(false);
    CHECK(host.features(2).empty());
    State s;
    uint32_t packet = 0;
    CHECK(service.snapshot(0, &s, &packet));
    service.step(false);
    std::vector<Bytes> f = host.features(2);
    CHECK(f.size() == 2 && starts(f[1], {0x87, 0x06, 0x09}));
    for (uint32_t i = 0; i < GameControllerService::kInUseRounds / 2; ++i) {
      if (i % 50 == 0) (void)service.snapshot(0, &s, &packet);
      service.step(false);
    }
    CHECK(host.features(2).size() == 2);
    for (uint32_t i = 0; i < GameControllerService::kInUseRounds + 1; ++i) service.step(false);
    f = host.features(2);
    CHECK(f.size() == 4 && starts(f[2], {0x85}) && starts(f[3], {0x8E}));
    // Rumble through the service; then the Deck's controller pressed.
    CHECK(service.set_vibration(0, 0x1000, 0x1000) && starts(host.features(2).back(), {0xEB}));
    host.input[0x83].push_back(deck_state(steam::kBitStart, 0, 0, 0, 0, 0, 0));
    service.step(false);
    CHECK(service.snapshot(0, &s, &packet) && s.buttons == kStart);
    service.stop();
  }
  {
    // The 2015 receiver: four slots wait; the paired one gets a player slot when it says so.
    FakeHost host;
    host.plug(0x28DE, 0x1142, receiver_2015());
    FakeBus bus;
    bus.hosts.push_back(&host);
    GameControllerService service(&bus, a);
    CHECK(service.start() && service.count() == 0);
    host.input[0x84].push_back(wireless_event(steam::kWirelessConnected));
    service.step(false);
    CHECK(service.count() == 1);
    host.input[0x84].push_back(wireless_event(steam::kWirelessDisconnected));
    service.step(false);
    service.step(false);
    CHECK(service.count() == 0);
    service.stop();
  }
  CHECK(a.live == 0);
}

// --- Over Bluetooth LE -----------------------------------------------------------------------------------------------------------------
struct FakeLink final : IHidReportLink {
  std::vector<Bytes> outputs, features;
  bool send_output(ConstByteView report) override { outputs.push_back(Bytes(report.data(), report.data() + report.size())); return true; }
  bool get_feature(uint8_t, ByteView, uint32_t*) override { return false; }
  bool set_feature(ConstByteView report) override { features.push_back(Bytes(report.data(), report.data() + report.size())); return true; }
};

// The messages a run of BLE segments carries (each message its segments' payloads, cut to the length its byte 1 gives).
static std::vector<Bytes> ble_messages(const std::vector<Bytes>& segments) {
  std::vector<Bytes> messages;
  Bytes current;
  for (const Bytes& s : segments) {
    if (s.size() != steam::kBleSegmentSize || s[0] != steam::kBleReportId) return {};
    if ((s[1] & 7) == 0) current.clear();
    current.insert(current.end(), s.begin() + 2, s.end());
    if (s[1] & steam::kBleSegmentLast) {
      current.resize(current.size() < 2u ? current.size() : 2u + current[1] < current.size() ? 2u + current[1] : current.size());
      messages.push_back(current);
    }
  }
  return messages;
}

static void test_bluetooth() {
  TestAllocator a;
  {
    FakeBus bus;
    GameControllerService service(&bus, a);
    CHECK(service.start());
    // The 2015 controller with its BLE firmware.
    BluetoothPadIdentity id;
    id.vendor_id = 0x28DE;
    id.product_id = 0x1106;
    id.le = true;
    CHECK(is_bluetooth_gamepad(id, ConstByteView()));
    FakeLink link;
    SharedPointer<HidPadChannel> channel = SharedPointer<HidPadChannel>::make(a);
    channel->attach(&link);
    CHECK(service.add(make_bluetooth_gamepad(a, channel, id, ConstByteView())) == 0);
    Info info;
    CHECK(service.info(0, &info) && info.protocol == Protocol::SteamController && (info.capabilities & kCapRumble) && !(info.capabilities & kCapBattery));
    // Its state: A and the stick, in one message of two segments.
    Bytes m = {static_cast<uint8_t>(steam::kBleTypeState | (steam::kBleButtons & 0xF0)), static_cast<uint8_t>((steam::kBleButtons | steam::kBleStick) >> 8)};
    m[0] |= steam::kBleStick & 0xF0;
    m.insert(m.end(), {0x80, 0x00, 0x00, 0x10, 0x00, 0x20, 0x00});
    m.resize(30, 0);
    uint8_t segments[steam::kBleSegmentSize * 2];
    CHECK(steam::segment_ble_command(ConstByteView(m.data(), m.size()), ByteView(segments)) == 2);
    channel->deliver(ConstByteView(segments, steam::kBleSegmentSize));
    channel->deliver(ConstByteView(segments + steam::kBleSegmentSize, steam::kBleSegmentSize));
    State s;
    uint32_t packet = 0;
    // The first poll asks for the second form of the state messages; nobody reads yet, so lizard mode stays on.
    for (int i = 0; i < 3; ++i) service.step(false);
    std::vector<Bytes> msgs = ble_messages(link.features);
    CHECK(msgs.size() == 1 && starts(msgs[0], {0x87, 0x03, steam::kSettingWirelessPacketVersion, 0x02, 0x00}) && msgs[0].size() == 5);
    CHECK(service.snapshot(0, &s, &packet) && s.buttons == kSouth && s.left_x == 0x10 && s.left_y == 0x20);
    // Read by a program: lizard off (clear the mappings, then the trackpads to none).
    service.step(false);
    msgs = ble_messages(link.features);
    CHECK(msgs.size() == 3 && starts(msgs[1], {0x81, 0x00}) && starts(msgs[2], {0x87, 0x09, 0x07, 0x07, 0x00, 0x08, 0x07, 0x00, 0x18, 0x00, 0x00}));
    // Rumble: a pulse train on the left pad, sent again while it runs; nothing to stop.
    link.features.clear();
    CHECK(service.set_vibration(0, 0xFFFF, 0));
    msgs = ble_messages(link.features);
    CHECK(msgs.size() == 1 && starts(msgs[0], {0x8F, 0x08, 0x01, 0xD0, 0x07}));   // (the left pad: 2000 us on)
    for (int i = 0; i < 61; ++i) { if (i % 50 == 0) (void)service.snapshot(0, &s, &packet); service.step(false); }
    CHECK(ble_messages(link.features).size() == 2);
    link.features.clear();
    CHECK(service.set_vibration(0, 0, 0) && link.features.empty());
    // Nobody reads for a while: lizard mode back on, the mouse on the right pad and the second form kept.
    for (uint32_t i = 0; i < GameControllerService::kInUseRounds + 2; ++i) service.step(false);
    msgs = ble_messages(link.features);
    CHECK(msgs.size() == 3 && starts(msgs[0], {0x85}) && starts(msgs[1], {0x8E}) && starts(msgs[2], {0x87, 0x06, 0x08, 0x00, 0x00, 0x31, 0x02, 0x00}));

    // The 2026 controller over BLE: its USB reports, commands as feature report 1, motors as output report 0x80.
    id.product_id = 0x1303;
    FakeLink ilink;
    SharedPointer<HidPadChannel> ichannel = SharedPointer<HidPadChannel>::make(a);
    ichannel->attach(&ilink);
    CHECK(service.add(make_bluetooth_gamepad(a, ichannel, id, ConstByteView())) == 1);
    const Bytes st = ibex_state(steam::kIbexB, 0, 0, 0, 0);
    ichannel->deliver(ConstByteView(st.data(), 54));
    service.step(false);
    CHECK(service.snapshot(1, &s, &packet) && s.buttons == kEast);
    service.step(false);
    CHECK(ilink.features.size() == 2 && ilink.features[0].size() == 64 && starts(ilink.features[0], {0x01, 0x81}) &&
          starts(ilink.features[1], {0x01, 0x87, 0x06, 0x09, 0x00, 0x00, 0x47, 0x00, 0x00}));
    CHECK(service.set_vibration(1, 0x4000, 0x8000) && ilink.outputs.size() == 1 && ilink.outputs[0].size() == steam::kIbexRumbleSize &&
          ilink.outputs[0][0] == steam::kIbexRumble);
    service.stop();
  }
  CHECK(a.live == 0);
}

static void test_catalog() {
  const CatalogEntry* e = find_controller(0x28DE, 0x1205);
  CHECK(e && e->protocol == Protocol::SteamDeck && strcmp(e->name, "Steam Deck Controller") == 0);
  e = find_controller(0x28DE, 0x1305);
  CHECK(e && e->protocol == Protocol::SteamController);
  CHECK(find_controller(0x28DE, 0x1106) && find_controller(0x28DE, 0x1303) && !find_controller(0x28DE, 0x2000));
  CHECK((protocol_capabilities(Protocol::SteamController) & (kCapRumble | kCapTriggers | kCapRightStick)) == (kCapRumble | kCapTriggers | kCapRightStick));
}

int main() {
  test_controller_2015_reports();
  test_deck_reports();
  test_ibex_reports();
  test_commands();
  test_ble();
  test_usb_wired_2015();
  test_usb_deck();
  test_usb_receiver_2015();
  test_usb_puck();
  test_service();
  test_bluetooth();
  test_catalog();
  printf("SteamControllerTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
