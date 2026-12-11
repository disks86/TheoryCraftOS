// Host-side tests for USB HID hot-plug: SystemInput::poll() against a fake host controller with keyboards, mice and tablets that are plugged in
// and pulled out. Keys and buttons held when a device leaves are released, the merged keyboard and mouse keep working, a port that gets a
// different device before anyone noticed is handled, and the storage driver and the input driver watch the same ports without taking events
// from each other.
#include <string>
#include <vector>
#include "FakeUsbSticks.hpp"
#include "Hardware/StorageDevice/SystemStorageDevices.hpp"
#include "Hardware/SystemInput.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Hardware/Keyboard/KeyboardBase.hpp"
#include "Hardware/Mouse/MouseBase.hpp"
#include "Hardware/Bus/Virtio/VirtioInputDevice.hpp"

using namespace hardware;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct Notes {
  std::vector<std::string> lines;
  static void add(void* self, StringView text) { static_cast<Notes*>(self)->lines.push_back(std::string(text.data(), text.size())); }
  bool has(const char* needle) const {
    for (const std::string& s : lines) if (s.find(needle) != std::string::npos) return true;
    return false;
  }
};

static FakeStickHost::Stick device(int hid) {
  FakeStickHost::Stick s = make_stick(Bytes());
  s.hid = hid;
  return s;
}

static Bytes keys(uint8_t modifiers, std::initializer_list<uint8_t> pressed) {
  Bytes r(8, 0);
  r[0] = modifiers;
  size_t i = 2;
  for (uint8_t k : pressed) if (i < 8) r[i++] = k;
  return r;
}

static std::vector<KeyEvent> drain_keys(SystemInput& in) {
  std::vector<KeyEvent> events;
  KeyEvent e;
  while (in.keyboard().poll(&e)) events.push_back(e);
  return events;
}

static std::vector<MouseEvent> drain_mouse(SystemInput& in) {
  std::vector<MouseEvent> events;
  MouseEvent e;
  while (in.mouse().poll(&e)) events.push_back(e);
  return events;
}

static bool has_key(const std::vector<KeyEvent>& v, uint8_t usage, bool pressed) {
  for (const KeyEvent& e : v) if (e.usage == usage && e.pressed == pressed) return true;
  return false;
}

struct Fixture {
  TestAllocator alloc;
  FakePci pci;
  FakeStickHost host;
  FakeUsb usb;
  Fixture() { usb.hosts.push_back(&host); }
};

static void test_keyboard() {
  Fixture f;
  {
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    Notes notes;
    input.set_notifier(Notes::add, &notes);
    CHECK(input.poll() == 0 && input.keyboards().count() == 0);

    FakeStickHost::Stick kb = device(1);
    f.host.plug(1, &kb);
    CHECK(input.poll() == 1 && input.keyboards().count() == 1 && input.mice().count() == 0);
    CHECK(strcmp(input.keyboards().at(0)->name(), "USB HID keyboard") == 0 && notes.has("USB HID keyboard: added"));
    CHECK(input.poll() == 0);   // (nothing new)
    CHECK(f.host.set_configurations > 0);

    f.host.send_report(1, keys(0x02, {key::kA}));   // left shift (bit 1) and A
    std::vector<KeyEvent> ev = drain_keys(input);
    CHECK(ev.size() == 2 && has_key(ev, key::kLeftShift, true) && has_key(ev, key::kA, true));
    CHECK(input.keyboard().modifiers() == 0x02);

    // pulled out with both held: both are released, and the merged keyboard has none left
    f.host.unplug(1);
    CHECK(input.poll() == 1);
    CHECK(input.keyboards().count() == 0 && notes.has("removed"));
    ev = drain_keys(input);
    CHECK(ev.size() == 2 && has_key(ev, key::kLeftShift, false) && has_key(ev, key::kA, false));
    CHECK(input.keyboard().modifiers() == 0);
    CHECK(drain_keys(input).empty() && input.poll() == 0);
    input.shutdown();
  }
  CHECK(f.alloc.live == 0);
}

static void test_media_keys() {
  Fixture f;
  {
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    Notes notes;
    input.set_notifier(Notes::add, &notes);
    FakeStickHost::Stick media = device(6), kb = device(1);
    f.host.plug(0, &media);
    f.host.plug(1, &kb);
    CHECK(input.poll() == 2 && input.keyboards().count() == 2 && input.mice().count() == 0 && notes.has("USB HID media keys: added"));
    f.host.send_report(0, Bytes({3, 0x05}));                                      // volume up and mute
    std::vector<KeyEvent> ev = drain_keys(input);
    CHECK(ev.size() == 2 && has_key(ev, key::kVolumeUp, true) && has_key(ev, key::kMute, true));
    f.host.send_report(0, Bytes({3, 0x01}));                                      // mute let go
    ev = drain_keys(input);
    CHECK(ev.size() == 1 && has_key(ev, key::kMute, false));
    f.host.send_report(0, Bytes({4, 0x7F}));                                      // another report id: not ours
    f.host.send_report(0, Bytes());
    f.host.send_report(0, Bytes({3}));                                            // too short: nothing is decoded, nothing changes
    CHECK(drain_keys(input).empty());
    f.host.send_report(1, keys(0, {key::kA}));                                    // the boot keyboard still works next to it
    ev = drain_keys(input);
    CHECK(ev.size() == 1 && has_key(ev, key::kA, true));
    // pulled out with the volume key held: it is released
    f.host.unplug(0);
    CHECK(input.poll() == 1 && input.keyboards().count() == 1);
    ev = drain_keys(input);
    CHECK(ev.size() == 1 && has_key(ev, key::kVolumeUp, false));
    input.shutdown();
  }
  CHECK(f.alloc.live == 0);
}

static void test_mouse_and_tablet() {
  Fixture f;
  {
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    FakeStickHost::Stick mouse = device(2), tablet = device(3);
    f.host.plug(0, &mouse);
    f.host.plug(2, &tablet);
    CHECK(input.poll() == 2 && input.mice().count() == 2 && input.keyboards().count() == 0);
    IMouse* m = input.mice().at(0);
    IMouse* t = input.mice().at(1);
    CHECK(m && t && strcmp(m->name(), "USB HID mouse") == 0 && !m->is_absolute());
    CHECK(strcmp(t->name(), "USB HID tablet") == 0 && t->is_absolute() && t->max_x() == 32767 && t->max_y() == 32767);

    f.host.send_report(0, Bytes({0x01, 5, static_cast<uint8_t>(-3)}));   // left button, right 5, up 3
    std::vector<MouseEvent> ev = drain_mouse(input);
    CHECK(ev.size() == 1 && ev[0].dx == 5 && ev[0].dy == -3 && ev[0].buttons == 1 && !ev[0].absolute);
    f.host.send_report(2, Bytes({0x02, 0x00, 0x40, 0x00, 0x20}));   // right button, x = 0x4000, y = 0x2000
    ev = drain_mouse(input);
    CHECK(ev.size() == 1 && ev[0].absolute && ev[0].x == 0x4000 && ev[0].y == 0x2000 && ev[0].buttons == 2);

    // both pulled out with a button held: each lets go of it, in the position it was
    f.host.unplug(0);
    f.host.unplug(2);
    CHECK(input.poll() == 2 && input.mice().count() == 0);
    ev = drain_mouse(input);
    CHECK(ev.size() == 2);
    bool relative_released = false, absolute_released = false;
    for (const MouseEvent& e : ev) {
      if (!e.absolute) relative_released = e.buttons == 0 && e.dx == 0 && e.dy == 0;
      else absolute_released = e.buttons == 0 && e.x == 0x4000 && e.y == 0x2000;
    }
    CHECK(relative_released && absolute_released);

    // a mouse with no button down leaves quietly
    FakeStickHost::Stick quiet = device(2);
    f.host.plug(1, &quiet);
    CHECK(input.poll() == 1);
    f.host.send_report(1, Bytes({0x00, 1, 1}));
    drain_mouse(input);
    f.host.unplug(1);
    CHECK(input.poll() == 1 && drain_mouse(input).empty());
    input.shutdown();
  }
  CHECK(f.alloc.live == 0);
}

static void test_several_keyboards() {
  Fixture f;
  {
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    FakeStickHost::Stick a = device(1), b = device(1);
    f.host.plug(0, &a);
    f.host.plug(1, &b);
    CHECK(input.poll() == 2 && input.keyboards().count() == 2);
    f.host.send_report(0, keys(0x01, {key::kA}));
    f.host.send_report(1, keys(0, {(key::kA + 1)}));
    std::vector<KeyEvent> ev = drain_keys(input);
    CHECK(ev.size() == 3 && has_key(ev, key::kA, true) && has_key(ev, (key::kA + 1), true) && has_key(ev, key::kLeftControl, true));
    CHECK(input.keyboard().modifiers() == 0x01);
    // the first goes: its keys are released, the second keeps working
    f.host.unplug(0);
    CHECK(input.poll() == 1 && input.keyboards().count() == 1);
    ev = drain_keys(input);
    CHECK(ev.size() == 2 && has_key(ev, key::kA, false) && has_key(ev, key::kLeftControl, false) && !has_key(ev, (key::kA + 1), false));
    CHECK(input.keyboard().modifiers() == 0);
    f.host.send_report(1, keys(0, {}));
    ev = drain_keys(input);
    CHECK(ev.size() == 1 && has_key(ev, (key::kA + 1), false));
    f.host.unplug(1);
    CHECK(input.poll() == 1 && input.keyboards().count() == 0);
    input.shutdown();
  }
  CHECK(f.alloc.live == 0);
}

static void test_replaced_before_noticed() {
  Fixture f;
  {
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    FakeStickHost::Stick kb = device(1), mouse = device(2);
    f.host.plug(3, &kb);
    CHECK(input.poll() == 1);
    f.host.send_report(3, keys(0, {(key::kA + 2)}));
    drain_keys(input);
    // the keyboard is replaced by a mouse in the same port between two looks
    f.host.unplug(3);
    f.host.plug(3, &mouse);
    CHECK(input.poll() == 2);
    CHECK(input.keyboards().count() == 0 && input.mice().count() == 1);
    std::vector<KeyEvent> ev = drain_keys(input);
    CHECK(ev.size() == 1 && has_key(ev, (key::kA + 2), false));
    // and a keyboard by a keyboard: the old object goes, a new one comes, and it does not inherit the old one's held keys
    FakeStickHost::Stick k1 = device(1), k2 = device(1);
    f.host.unplug(3);
    f.host.plug(0, &k1);
    CHECK(input.poll() == 2);
    f.host.send_report(0, keys(0, {(key::kA + 3)}));
    drain_keys(input);
    f.host.unplug(0);
    f.host.plug(0, &k2);
    CHECK(input.poll() == 2 && input.keyboards().count() == 1);
    ev = drain_keys(input);
    CHECK(ev.size() == 1 && has_key(ev, (key::kA + 3), false));
    f.host.send_report(0, keys(0, {(key::kA + 3)}));
    ev = drain_keys(input);
    CHECK(ev.size() == 1 && has_key(ev, (key::kA + 3), true));   // a fresh press, not a continuation
    input.shutdown();
  }
  CHECK(f.alloc.live == 0);
}

static void test_not_taken() {
  Fixture f;
  {
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    FakeStickHost::Stick vendor = device(4), stick = make_stick(stick_with_files()), broken = device(1), broken_tablet = device(3);
    broken.fail_start = true;
    broken_tablet.fail_start = true;
    f.host.plug(0, &vendor);
    f.host.plug(1, &stick);
    f.host.plug(2, &broken);
    f.host.plug(3, &broken_tablet);
    CHECK(input.poll() == 0 && input.keyboards().count() == 0 && input.mice().count() == 0);
    f.host.unplug(0);
    f.host.unplug(1);
    f.host.unplug(2);
    f.host.unplug(3);
    CHECK(input.poll() == 0);
    input.shutdown();
  }
  CHECK(f.alloc.live == 0);
}

static void test_more_than_fit() {
  // three controllers with four ports each: twelve keyboards, room for eight
  TestAllocator alloc;
  FakePci pci;
  FakeStickHost hosts[3];
  FakeUsb usb;
  for (FakeStickHost& h : hosts) usb.hosts.push_back(&h);
  {
    SystemInput input(pci, usb, alloc, nullptr);
    FakeStickHost::Stick sticks[12];
    for (int i = 0; i < 12; ++i) {
      sticks[i] = device(1);
      hosts[i / 4].plug(i % 4, &sticks[i]);
    }
    CHECK(input.poll() == CompositeKeyboard::kMaxKeyboards && input.keyboards().count() == CompositeKeyboard::kMaxKeyboards);
    // taking one away makes room, but the devices that did not fit before are not retried (their generation was seen)
    hosts[0].unplug(0);
    CHECK(input.poll() == 1 && input.keyboards().count() == CompositeKeyboard::kMaxKeyboards - 1);
    FakeStickHost::Stick again = device(1);
    hosts[0].plug(0, &again);
    CHECK(input.poll() == 1 && input.keyboards().count() == CompositeKeyboard::kMaxKeyboards);
    for (int i = 0; i < 12; ++i) hosts[i / 4].unplug(i % 4);
    input.poll();
    CHECK(input.keyboards().count() == 0);
    input.shutdown();
  }
  CHECK(alloc.live == 0);
}

static void test_shared_bus() {
  // the storage driver and the input driver both watch the same ports; neither takes the other's changes away
  Fixture f;
  {
    SystemStorageDevices storage(f.pci, &f.usb, f.alloc, nullptr);
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    FakeStickHost::Stick stick = make_stick(stick_with_files()), kb = device(1);
    f.host.plug(0, &stick);
    f.host.plug(1, &kb);
    StorageEvent e;
    CHECK(input.poll() == 1 && input.keyboards().count() == 1);    // (the input driver looks first and services the controller)
    CHECK(storage.poll(&e) && e.kind == StorageEvent::Kind::Added && !storage.poll(&e) && storage.count() == 1);
    f.host.unplug(1);
    f.host.unplug(0);
    CHECK(storage.poll(&e) && e.kind == StorageEvent::Kind::Removed);   // (now the storage driver looks first)
    CHECK(input.poll() == 1 && input.keyboards().count() == 0);
    e = StorageEvent();
    input.shutdown();
    storage.shutdown();
  }
  CHECK(f.alloc.live == 0);
}

// A driver SystemInput knows nothing about brings its devices through an IInputDeviceSource.
struct FakeKeyboard final : KeyboardBase {
  std::vector<std::pair<uint8_t, bool>> script;
  const char* name() const override { return "fake keyboard"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  void fetch() override { for (auto& e : script) push(e.first, e.second); script.clear(); }
  void on_release_all() override { push(key::kA, false); }
};
struct FakeMouse final : MouseBase {
  const char* name() const override { return "fake mouse"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  bool is_absolute() const override { return false; }
  uint32_t max_x() const override { return 0; }
  uint32_t max_y() const override { return 0; }
  void fetch() override {}
};
struct FakeSource final : IInputDeviceSource {
  FakeKeyboard keyboard;
  FakeMouse mouse;
  bool present = false, attached = false;
  uint32_t detaches = 0;
  const char* name() const override { return "fake source"; }
  uint32_t poll(IInputSink& sink) override {
    if (present && !attached) { attached = sink.add_keyboard(&keyboard) && sink.add_mouse(&mouse); sink.notify(StringView("fake source: keyboard added")); return 2; }
    if (!present && attached) { keyboard.release_all(); sink.remove_keyboard(&keyboard); sink.remove_mouse(&mouse); attached = false; return 2; }
    return 0;
  }
  void detach_all(IInputSink& sink) override { ++detaches; present = false; poll(sink); }
};

static void test_source() {
  Fixture f;
  {
    SystemInput input(f.pci, f.usb, f.alloc, nullptr);
    Notes notes;
    input.set_notifier(Notes::add, &notes);
    FakeSource source;
    CHECK(input.add_source(&source) && input.add_source(&source) && input.source_count() == 1);
    CHECK(input.poll() == 0 && input.keyboards().count() == 0);
    source.present = true;
    CHECK(input.poll() == 2 && input.keyboards().count() == 1 && input.mice().count() == 1 && notes.has("fake source"));
    source.keyboard.script = {{key::kA, true}};
    std::vector<KeyEvent> ev = drain_keys(input);
    CHECK(ev.size() == 1 && ev[0].usage == key::kA && ev[0].pressed);
    // the device goes: its held key is released and delivered
    source.present = false;
    CHECK(input.poll() == 2 && input.keyboards().count() == 0);
    ev = drain_keys(input);
    CHECK(ev.size() == 1 && !ev[0].pressed);
    // removing a source detaches what it still has; more sources than there is room for are refused
    source.present = true;
    input.poll();
    CHECK(input.keyboards().count() == 1 && input.remove_source(&source) && source.detaches == 1 && input.keyboards().count() == 0 && !input.remove_source(&source));
    FakeSource many[SystemInput::kMaxSources + 1];
    uint32_t added = 0;
    for (FakeSource& s : many) added += input.add_source(&s);
    CHECK(added == SystemInput::kMaxSources && input.add_source(nullptr) == false);
    many[0].present = true;
    input.poll();
    input.shutdown();
    CHECK(many[0].detaches == 1 && input.source_count() == 0 && input.keyboards().count() == 0);
  }
  CHECK(f.alloc.live == 0);
}

// --- the virtio-input status queue, against a device made of the queue's rings: the driver's EV_LED events are posted device-readable, one per
// buffer, and the buffers come back once the device has used them.

// The device's side of a virtqueue (split rings, as the driver lays them out). (The casts read the rings at the addresses the queue gives the
// device; on the host those are the rings' own addresses.)
struct FakeVirtioDevice {
  Virtqueue& q;
  uint16_t seen = 0, used = 0;
  struct Descriptor { uint64_t address; uint32_t length; uint16_t flags, next; };
  const Descriptor& descriptor(uint16_t i) const { return reinterpret_cast<const Descriptor*>(q.descriptor_address())[i]; }
  uint16_t available() const { return reinterpret_cast<volatile const uint16_t*>(q.available_address())[1]; }
  uint16_t available_slot(uint16_t i) const { return reinterpret_cast<volatile const uint16_t*>(q.available_address())[2 + i % q.size()]; }
  // The events posted since the last call, with the buffers they came in (the device keeps them until give_back).
  std::vector<std::pair<uint16_t, VirtioInputEvent>> take() {
    std::vector<std::pair<uint16_t, VirtioInputEvent>> v;
    for (; seen != available(); ++seen) {
      const uint16_t id = available_slot(seen);
      const Descriptor& d = descriptor(id);
      CHECK(d.length == sizeof(VirtioInputEvent) && (d.flags & 2) == 0);   // (one event, and the device reads it)
      v.push_back({id, *reinterpret_cast<const VirtioInputEvent*>(d.address)});
    }
    return v;
  }
  void give_back(uint16_t id) {
    uint8_t* ring = reinterpret_cast<uint8_t*>(q.used_address());
    uint32_t* element = reinterpret_cast<uint32_t*>(ring + 4 + 8 * uint64_t{static_cast<uint16_t>(used % q.size())});
    element[0] = id;
    element[1] = 0;
    ++used;
    __atomic_store_n(reinterpret_cast<uint16_t*>(ring + 2), used, __ATOMIC_RELEASE);
  }
};

static void test_virtio_status_queue() {
  TestAllocator alloc;
  {
    Virtqueue q;
    CHECK(q.init(alloc, 8));
    VirtioInputStatusQueue status;
    CHECK(!status.ready() && !status.post(ArrayView<const VirtioInputEvent>()));
    CHECK(status.init(&q, alloc) && status.ready() && status.in_flight() == 0);
    FakeVirtioDevice dev{q};
    const VirtioInputEvent leds[3] = {{kEvLed, kLedNumLock, 1}, {kEvLed, kLedCapsLock, 0}, {kEvLed, kLedScrollLock, 1}};
    CHECK(status.post(ArrayView<const VirtioInputEvent>(leds, 3)) && status.in_flight() == 3);
    auto got = dev.take();
    CHECK(got.size() == 3 && got[0].second.type == kEvLed && got[0].second.code == 0 && got[0].second.value == 1 && got[1].second.code == 1 &&
          got[1].second.value == 0 && got[2].second.code == 2 && got[2].second.value == 1);
    CHECK(got[0].first != got[1].first && got[1].first != got[2].first && got[0].first != got[2].first);
    // the queue holds 8: a second set fits, a third does not until the device gives buffers back
    CHECK(status.post(ArrayView<const VirtioInputEvent>(leds, 3)) && status.in_flight() == 6);
    CHECK(!status.post(ArrayView<const VirtioInputEvent>(leds, 3)) && status.in_flight() == 6);   // (nothing of it posted)
    auto second = dev.take();
    CHECK(second.size() == 3);
    for (const auto& e : got) dev.give_back(e.first);
    dev.give_back(200);                                                                          // (an id that is not one of the queue's)
    CHECK(status.in_flight() == 3);
    CHECK(status.post(ArrayView<const VirtioInputEvent>(leds, 3)) && status.in_flight() == 6);
    auto again = dev.take();
    CHECK(again.size() == 3 && again[2].second.code == kLedScrollLock);
    // many rounds: the buffers go round and nothing is lost
    uint32_t posted = 0, matched = 0;
    std::vector<uint16_t> held;
    for (const auto& e : second) held.push_back(e.first);
    for (const auto& e : again) held.push_back(e.first);
    for (int round = 0; round < 200; ++round) {
      for (uint16_t id : held) dev.give_back(id);
      held.clear();
      const VirtioInputEvent one[1] = {{kEvLed, kLedCapsLock, static_cast<uint32_t>(round & 1)}};
      if (status.post(ArrayView<const VirtioInputEvent>(one, 1))) ++posted;
      for (const auto& e : dev.take()) { held.push_back(e.first); matched += e.second.value == static_cast<uint32_t>(round & 1); }
    }
    CHECK(posted == 200 && matched == 200 && status.in_flight() == 1);
    status.release(alloc);
    q.release(alloc);
  }
  CHECK(alloc.live == 0);
}

int main() {
  test_virtio_status_queue();
  test_keyboard();
  test_media_keys();
  test_mouse_and_tablet();
  test_several_keyboards();
  test_replaced_before_noticed();
  test_not_taken();
  test_more_than_fit();
  test_shared_bus();
  test_source();
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("InputHotplugTest: all passed\n");
  return 0;
}
