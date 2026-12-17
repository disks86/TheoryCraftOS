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

#include "Hardware/Bluetooth/HidOverGatt.hpp"
#include "Hardware/GameController/Bluetooth/BluetoothGamepad.hpp"
#include "Hardware/GameController/GameControllerService.hpp"

namespace hardware {

namespace {
constexpr uint16_t kDeviceInformation = 0x180A, kPnpId = 0x2A50;
constexpr uint8_t kReportInput = 1, kReportOutput = 2, kReportFeature = 3;
constexpr uint16_t kHidService = 0x1812, kReportMap = 0x2A4B, kReport = 0x2A4D, kBootKeyboardInput = 0x2A22, kBootKeyboardOutput = 0x2A32, kBootMouseInput = 0x2A33,
                   kProtocolMode = 0x2A4E, kReportReference = 0x2908;

void copy_text(char* out, uint32_t capacity, const char* text) {
  uint32_t n = 0;
  for (; text[n] && n + 1 < capacity; ++n) out[n] = text[n];
  out[n] = 0;
}

// The boot keyboard's output report (HID 1.11 appendix B.1): one byte, LEDs 1 to 5 (Num Lock, Caps Lock, Scroll Lock, Compose, Kana) in bits 0 to 4.
hid::LedReport boot_keyboard_leds() {
  hid::LedReport r;
  r.present = true;
  r.bits = 8;
  hid::InputField f;
  f.page = hid::kPageLed;
  f.usage_min = 1;
  f.usage_max = 5;
  f.bit_size = 1;
  f.count = 5;
  f.logical_max = 1;
  f.variable = true;
  r.fields[0] = f;
  r.field_count = 1;
  return r;
}

// The fixed layouts of the boot protocol, as input reports: a keyboard (modifiers, one reserved byte, six keys) and a mouse (three buttons, X, Y).
hid::InputReport boot_keyboard() {
  hid::InputReport r;
  r.app_page = hid::kPageGenericDesktop;
  r.app_usage = hid::kUsageKeyboard;
  hid::InputField modifiers;
  modifiers.page = hid::kPageKeyboard;
  modifiers.usage_min = 0xE0;
  modifiers.usage_max = 0xE7;
  modifiers.bit_offset = 0;
  modifiers.bit_size = 1;
  modifiers.count = 8;
  modifiers.variable = true;
  hid::InputField keys;
  keys.page = hid::kPageKeyboard;
  keys.usage_min = 0;
  keys.usage_max = 0xFF;
  keys.bit_offset = 16;
  keys.bit_size = 8;
  keys.count = 6;
  r.fields[0] = modifiers;
  r.fields[1] = keys;
  r.field_count = 2;
  r.bits = 64;
  return r;
}

hid::InputReport boot_mouse() {
  hid::InputReport r;
  r.app_page = hid::kPageGenericDesktop;
  r.app_usage = hid::kUsageMouse;
  hid::InputField buttons;
  buttons.page = hid::kPageButton;
  buttons.usage_min = 1;
  buttons.usage_max = 3;
  buttons.bit_size = 1;
  buttons.count = 3;
  buttons.variable = true;
  hid::InputField x;
  x.page = hid::kPageGenericDesktop;
  x.usage_min = x.usage_max = hid::kUsageX;
  x.bit_offset = 8;
  x.bit_size = 8;
  x.logical_min = -127;
  x.logical_max = 127;
  x.variable = x.relative = true;
  hid::InputField y = x;
  y.usage_min = y.usage_max = hid::kUsageY;
  y.bit_offset = 16;
  r.fields[0] = buttons;
  r.fields[1] = x;
  r.fields[2] = y;
  r.field_count = 3;
  r.bits = 24;
  return r;
}
}

// ------------------------------------------------------------------ the devices

// (with the lock held) The keys of the keyboard report and of the consumer report make one state: the modifiers of the first, every key of both.
void BluetoothHidKeyboard::queue(const hid::KeyboardState& combined) {
  if (count_ == kRing) {                                    // full: the newest state replaces the one before it (the latest state is what counts)
    ring_[(head_ + count_ - 1) % kRing] = combined;
    return;
  }
  ring_[(head_ + count_) % kRing] = combined;
  ++count_;
}

void BluetoothHidKeyboard::deliver(const hid::KeyboardState& state) {
  kernel::ScopedMutex guard(mutex_);
  typed_ = state;
  hid::KeyboardState combined = state;
  for (uint32_t i = 0; i < media_.key_count && combined.key_count < hid::KeyboardState::kMaxKeys; ++i) combined.keys[combined.key_count++] = media_.keys[i];
  queue(combined);
}

void BluetoothHidKeyboard::deliver_consumer(const hid::KeyboardState& state) {
  kernel::ScopedMutex guard(mutex_);
  media_ = state;
  hid::KeyboardState combined = typed_;
  for (uint32_t i = 0; i < media_.key_count && combined.key_count < hid::KeyboardState::kMaxKeys; ++i) combined.keys[combined.key_count++] = media_.keys[i];
  queue(combined);
}

void BluetoothHidKeyboard::fetch() {
  for (;;) {
    hid::KeyboardState state;
    {
      kernel::ScopedMutex guard(mutex_);
      if (count_ == 0) return;
      state = ring_[head_];
      head_ = (head_ + 1) % kRing;
      --count_;
    }
    diff_.update(state, [this](uint8_t usage, bool pressed) { push(usage, pressed); });
  }
}

void BluetoothHidKeyboard::set_led_report(const hid::LedReport& report, bool with_id) {
  kernel::ScopedMutex guard(mutex_);
  leds_ = report;
  leds_with_id_ = with_id;
  led_pending_ = false;
}

bool BluetoothHidKeyboard::has_leds() const {
  kernel::ScopedMutex guard(mutex_);
  return leds_.present;
}

// (KeyboardBase's lock held) The report that shows `locks`, waiting for the profile.
bool BluetoothHidKeyboard::write_leds(uint8_t locks) {
  kernel::ScopedMutex guard(mutex_);
  if (!leds_.present) return true;   // (a keyboard without LEDs)
  const uint32_t at = leds_with_id_ ? 1 : 0;
  uint32_t length = 0;
  if (!hid::build_led_report(leds_, locks, ByteView(led_data_).subview(at), &length)) [[unlikely]] return false;
  if (leds_with_id_) led_data_[0] = leds_.id;
  led_length_ = at + length;
  led_pending_ = true;
  return true;
}

bool BluetoothHidKeyboard::take_led_report(ByteView out, uint32_t* length) {
  kernel::ScopedMutex guard(mutex_);
  *length = 0;
  if (!led_pending_ || led_length_ > out.size()) return false;
  out.first(led_length_).copy_from(ConstByteView(led_data_).first(led_length_));
  *length = led_length_;
  led_pending_ = false;
  return true;
}

void BluetoothHidKeyboard::on_release_all() {
  {
    kernel::ScopedMutex guard(mutex_);
    count_ = 0;
    typed_ = hid::KeyboardState();
    media_ = hid::KeyboardState();
  }
  diff_.release_all([this](uint8_t usage, bool pressed) { push(usage, pressed); });
}

void BluetoothHidMouse::deliver(const MouseEvent& event) {
  kernel::ScopedMutex guard(mutex_);
  if (count_ == kRing) {                                    // full: fold the new event into the last one
    MouseEvent& last = ring_[(head_ + count_ - 1) % kRing];
    last.dx += event.dx;
    last.dy += event.dy;
    last.wheel += event.wheel;
    last.wheel_x += event.wheel_x;
    last.buttons = event.buttons;
    if (event.absolute) { last.x = event.x; last.y = event.y; }
    return;
  }
  ring_[(head_ + count_) % kRing] = event;
  ++count_;
}

void BluetoothHidMouse::fetch() {
  for (;;) {
    MouseEvent e;
    {
      kernel::ScopedMutex guard(mutex_);
      if (count_ == 0) return;
      e = ring_[head_];
      head_ = (head_ + 1) % kRing;
      --count_;
    }
    last_ = e;
    push(e);
  }
}

void BluetoothHidMouse::on_release_all() {
  {
    kernel::ScopedMutex guard(mutex_);
    count_ = 0;
  }
  if (last_.buttons == 0) return;
  MouseEvent e = last_;
  e.buttons = 0;
  e.dx = e.dy = e.wheel = e.wheel_x = 0;
  last_ = e;
  push(e);
}

// ------------------------------------------------------------------ game controllers

bool GattPadLink::add_output(uint8_t id, int characteristic, bool without_response) {
  kernel::ScopedMutex guard(mutex_);
  if (count_ == kMaxOutputs) return false;
  Output& o = outputs_[count_++];
  o.id = id;
  o.characteristic = characteristic;
  o.without_response = without_response;
  return true;
}

bool GattPadLink::add_feature(uint8_t id, int characteristic) {
  kernel::ScopedMutex guard(mutex_);
  if (feature_id_count_ == kMaxFeatureIds) [[unlikely]] return false;
  feature_ids_[feature_id_count_++] = FeatureId{id, characteristic};
  return true;
}

bool GattPadLink::set_feature(ConstByteView report) {
  if (report.empty() || report.size() - 1 > kMaxOutput) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  int characteristic = -1;
  for (uint32_t i = 0; i < feature_id_count_; ++i)
    if (feature_ids_[i].id == report[0]) characteristic = feature_ids_[i].characteristic;
  if (characteristic < 0 || feature_count_ == kFeatureQueue) [[unlikely]] return false;   // (no such report, or the queue is full)
  FeatureWrite& w = features_[(feature_head_ + feature_count_) % kFeatureQueue];
  const ConstByteView value = report.dropped(1);     // (the id is the characteristic's)
  w.characteristic = characteristic;
  ByteView(w.data).first(value.size()).copy_from(value);
  w.length = static_cast<uint32_t>(value.size());
  ++feature_count_;
  return true;
}

bool GattPadLink::send_output(ConstByteView report) {
  if (report.empty() || report.size() - 1 > kMaxOutput) return false;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    Output& o = outputs_[i];
    if (o.id != report[0]) continue;
    const ConstByteView value = report.dropped(1);     // (over GATT the id is the characteristic's, not part of the value)
    ByteView(o.data).first(value.size()).copy_from(value);
    o.length = static_cast<uint32_t>(value.size());
    o.pending = true;
    return true;
  }
  return false;
}

void GattPadLink::flush(IBluetoothRemote& remote) {
  // The commands first, in order, each with a response (the next is written once the device took the last).
  for (;;) {
    uint8_t value[kMaxOutput];
    uint32_t length = 0;
    int characteristic = -1;
    {
      kernel::ScopedMutex guard(mutex_);
      if (feature_count_ == 0) break;
      const FeatureWrite& w = features_[feature_head_];
      ByteView(value).first(w.length).copy_from(ConstByteView(w.data).first(w.length));
      length = w.length;
      characteristic = w.characteristic;
      feature_head_ = (feature_head_ + 1) % kFeatureQueue;
      --feature_count_;
    }
    (void)remote.write(characteristic, ConstByteView(value).first(length), true);
  }
  for (uint32_t i = 0; i < kMaxOutputs; ++i) {
    uint8_t value[kMaxOutput];
    uint32_t length = 0;
    int characteristic = -1;
    bool with_response = true;
    {
      kernel::ScopedMutex guard(mutex_);
      if (i >= count_ || !outputs_[i].pending) continue;
      Output& o = outputs_[i];
      ByteView(value).first(o.length).copy_from(ConstByteView(o.data).first(o.length));
      length = o.length;
      characteristic = o.characteristic;
      with_response = !o.without_response;
      o.pending = false;
    }
    (void)remote.write(characteristic, ConstByteView(value).first(length), with_response);   // (the lock is not held for the traffic)
  }
}

// A game controller: its input reports routed to a channel, its output reports to a link, the pad to the game controller service.
bool HidOverGatt::attach_pad(IBluetoothRemote& remote, Record& record, ConstByteView descriptor, const hid::ReportMap& map) {
  if (!game_controllers_) return false;
  const GattDatabase& db = remote.database();
  BluetoothPadIdentity identity;
  identity.le = true;
  identity.name = remote.info().name;
  const int pnp = db.find_characteristic(Uuid::from16(kPnpId), Uuid::from16(kDeviceInformation));
  uint8_t id_value[8];
  uint32_t id_length = 0;
  if (pnp >= 0 && remote.read(pnp, ByteView(id_value), &id_length) == AttStatus::Ok && id_length >= 5) {   // source, vendor, product, version
    identity.vendor_id = static_cast<uint16_t>(id_value[1] | (id_value[2] << 8));
    identity.product_id = static_cast<uint16_t>(id_value[3] | (id_value[4] << 8));
  }
  if (!is_bluetooth_gamepad(identity, descriptor)) return false;

  const int service = db.find_service(Uuid::from16(kHidService));
  SharedPointer<GattPadLink> link = SharedPointer<GattPadLink>::make(allocator_);
  SharedPointer<HidPadChannel> channel = SharedPointer<HidPadChannel>::make(allocator_);
  if (!link || !channel) [[unlikely]] return false;
  int route_characteristic[kMaxReports] = {};
  uint32_t routes = 0;
  for (uint32_t c = 0; c < db.characteristic_count; ++c) {
    const GattCharacteristic& ch = db.characteristics[c];
    if (ch.service != service || ch.uuid != Uuid::from16(kReport)) continue;
    uint16_t reference = 0;
    for (uint32_t d = 0; d < db.descriptor_count; ++d)
      if (db.descriptors[d].characteristic == c && db.descriptors[d].uuid == Uuid::from16(kReportReference)) reference = db.descriptors[d].handle;
    uint8_t ref[4];
    uint32_t ref_length = 0;
    if (reference == 0 || remote.read_descriptor(reference, ByteView(ref), &ref_length) != AttStatus::Ok || ref_length < 2) continue;
    if (ref[1] == kReportInput && (ch.properties & gatt::kPropNotify) && routes < kMaxReports && map.find(ref[0])) {
      Route route;
      route.value_handle = ch.value_handle;
      route.pad = true;
      route.report_id = ref[0];
      route_characteristic[routes] = static_cast<int>(c);
      record.routes[routes++] = route;
    } else if (ref[1] == kReportOutput && (ch.properties & (gatt::kPropWrite | gatt::kPropWriteWithoutResponse))) {
      (void)link->add_output(ref[0], static_cast<int>(c), (ch.properties & gatt::kPropWriteWithoutResponse) != 0);
    } else if (ref[1] == kReportFeature && (ch.properties & gatt::kPropWrite)) {
      (void)link->add_feature(ref[0], static_cast<int>(c));
    }
  }
  if (routes == 0) return false;
  channel->attach(link.get());
  UniquePointer<IGameController> pad = make_bluetooth_gamepad(allocator_, channel, identity, descriptor);
  if (!pad) [[unlikely]] {
    channel->detach();
    return false;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    record.route_count = routes;
    record.channel = channel;
    record.link = link;
  }
  uint32_t subscribed = 0;
  for (uint32_t i = 0; i < routes; ++i)
    if (remote.subscribe(route_characteristic[i], false, this) == AttStatus::Ok) ++subscribed;
  if (subscribed == 0 || game_controllers_->add(util::move(pad)) < 0) {   // (every slot taken: the pad is not served, the device is let go)
    kernel::ScopedMutex guard(mutex_);
    record.route_count = 0;
    return false;
  }
  return true;
}

void HidOverGatt::service(IBluetoothRemote& remote) {
  SharedPointer<GattPadLink> link;
  uint8_t led[BluetoothHidKeyboard::kMaxLedReport];
  uint32_t led_length = 0;
  bool have_led = false, with_response = false;
  int led_characteristic = -1;
  {
    kernel::ScopedMutex guard(mutex_);
    Record* record = record_for(remote.id());
    if (!record || record->gone) return;
    link = record->link;          // (a reference of its own: the record may be cleared meanwhile)
    if (record->keyboard && record->led_characteristic >= 0) {
      have_led = record->keyboard->take_led_report(ByteView(led), &led_length);
      led_characteristic = record->led_characteristic;
      with_response = record->led_with_response;
    }
  }
  // The keyboard's LEDs: the output report's value (without the id, which the characteristic stands for). (The lock is not held for the traffic.)
  if (have_led && remote.write(led_characteristic, ConstByteView(led).first(led_length), with_response) == AttStatus::Ok) {
    kernel::ScopedMutex guard(mutex_);
    ++led_reports_;
  }
  if (link) link->flush(remote);
}

uint32_t HidOverGatt::led_reports() const {
  kernel::ScopedMutex guard(mutex_);
  return led_reports_;
}

// ------------------------------------------------------------------ the profile

bool HidOverGatt::matches(const BluetoothDeviceInfo&, const GattDatabase& database) const { return database.find_service(Uuid::from16(kHidService)) >= 0; }

HidOverGatt::Record* HidOverGatt::record_for(uint32_t remote_id) {
  for (Record& r : records_)
    if (r.used && r.remote_id == remote_id) return &r;
  return nullptr;
}

uint32_t HidOverGatt::device_count() const {
  uint32_t n = 0;
  for (const Record& r : records_) n += r.used && r.ready && !r.gone;
  return n;
}

bool HidOverGatt::attach(IBluetoothRemote& remote) {
  Record* record = nullptr;
  {
    kernel::ScopedMutex guard(mutex_);
    for (Record& r : records_)
      if (!r.used) { record = &r; break; }
    if (!record) return false;
    record->clear();
    record->used = true;
    record->remote_id = remote.id();
    copy_text(record->label, sizeof record->label, remote.info().name[0] ? remote.info().name : "Bluetooth device");
  }
  // (the traffic below can bring notifications in: the lock is not held for it)
  const bool ok = attach_reports(remote, *record) || attach_boot(remote, *record);
  kernel::ScopedMutex guard(mutex_);
  if (!ok) { record->clear(); return false; }
  record->ready = true;
  return true;
}

bool HidOverGatt::attach_reports(IBluetoothRemote& remote, Record& record) {
  const GattDatabase& db = remote.database();
  const int service = db.find_service(Uuid::from16(kHidService));
  const int map_index = db.find_characteristic(Uuid::from16(kReportMap), Uuid::from16(kHidService));
  if (service < 0 || map_index < 0) return false;
  uint8_t descriptor[kMaxMap];
  uint32_t length = 0;
  if (remote.read(map_index, ByteView(descriptor), &length) != AttStatus::Ok || length == 0) return false;
  UniquePointer<hid::ReportMap> map = UniquePointer<hid::ReportMap>::make(allocator_);
  if (!map || !hid::parse_report_map(ConstByteView(descriptor, length), map.get())) [[unlikely]] return false;
  if (attach_pad(remote, record, ConstByteView(descriptor, length), *map)) return true;
  if (record.channel) return false;      // (a pad that could not be served is not a keyboard either)

  bool want_keyboard = false, want_mouse = false, want_consumer = false;
  int route_characteristic[kMaxReports] = {};
  for (uint32_t c = 0; c < db.characteristic_count && record.route_count < kMaxReports; ++c) {
    const GattCharacteristic& ch = db.characteristics[c];
    if (ch.service != service || ch.uuid != Uuid::from16(kReport) || !(ch.properties & gatt::kPropNotify)) continue;
    uint16_t reference = 0;
    for (uint32_t d = 0; d < db.descriptor_count; ++d)
      if (db.descriptors[d].characteristic == c && db.descriptors[d].uuid == Uuid::from16(kReportReference)) reference = db.descriptors[d].handle;
    uint8_t ref[4];
    uint32_t ref_length = 0;
    if (reference == 0 || remote.read_descriptor(reference, ByteView(ref), &ref_length) != AttStatus::Ok || ref_length < 2 || ref[1] != 1) continue;     // (input reports only)
    const hid::InputReport* report = map->find(ref[0]);
    if (!report) continue;
    Route route;
    route.value_handle = ch.value_handle;
    if (report->app_page == hid::kPageGenericDesktop && report->app_usage == hid::kUsageKeyboard && !want_keyboard) {
      if (!route.keyboard_decoder.init(*report)) continue;
      route.keyboard = true;
      want_keyboard = true;
    } else if (report->app_page == hid::kPageConsumer && report->app_usage == 1 && !want_consumer) {      // the media keys
      if (!route.consumer_decoder.init(*report)) continue;
      route.consumer = true;
      want_consumer = true;
    } else if (report->app_page == hid::kPageGenericDesktop && (report->app_usage == hid::kUsageMouse || report->app_usage == hid::kUsagePointer) && !want_mouse) {
      if (!route.pointer_decoder.init(*report)) continue;
      want_mouse = true;
    } else {
      continue;
    }
    route_characteristic[record.route_count] = static_cast<int>(c);
    record.routes[record.route_count++] = route;
  }
  if (record.route_count == 0) return false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (want_keyboard || want_consumer) record.keyboard = UniquePointer<BluetoothHidKeyboard>::make(allocator_);
    if (want_mouse) {
      record.mouse = UniquePointer<BluetoothHidMouse>::make(allocator_);
      for (uint32_t i = 0; i < record.route_count; ++i)
        if (!record.routes[i].keyboard && !record.routes[i].consumer && record.mouse) record.mouse->configure(record.routes[i].pointer_decoder.absolute(), record.routes[i].pointer_decoder.max_x(), record.routes[i].pointer_decoder.max_y());
    }
  }
  // The keyboard's LEDs: the output Report characteristic whose report reference names the map's LED report.
  if (want_keyboard && map->leds.present) {
    for (uint32_t c = 0; c < db.characteristic_count; ++c) {
      const GattCharacteristic& ch = db.characteristics[c];
      if (ch.service != service || ch.uuid != Uuid::from16(kReport) || !(ch.properties & (gatt::kPropWrite | gatt::kPropWriteWithoutResponse))) continue;
      uint16_t reference = 0;
      for (uint32_t d = 0; d < db.descriptor_count; ++d)
        if (db.descriptors[d].characteristic == c && db.descriptors[d].uuid == Uuid::from16(kReportReference)) reference = db.descriptors[d].handle;
      uint8_t ref[4];
      uint32_t ref_length = 0;
      if (reference == 0 || remote.read_descriptor(reference, ByteView(ref), &ref_length) != AttStatus::Ok || ref_length < 2) continue;
      if (ref[1] != kReportOutput || ref[0] != map->leds.id) continue;
      kernel::ScopedMutex guard(mutex_);
      if (record.keyboard) record.keyboard->set_led_report(map->leds, false);
      record.led_characteristic = static_cast<int>(c);
      record.led_with_response = !(ch.properties & gatt::kPropWriteWithoutResponse);
      break;
    }
  }
  uint32_t subscribed = 0;
  for (uint32_t i = 0; i < record.route_count; ++i)
    if (remote.subscribe(route_characteristic[i], false, this) == AttStatus::Ok) ++subscribed;
  return subscribed > 0 && (record.keyboard || record.mouse);
}

bool HidOverGatt::attach_boot(IBluetoothRemote& remote, Record& record) {
  const GattDatabase& db = remote.database();
  const int keyboard = db.find_characteristic(Uuid::from16(kBootKeyboardInput), Uuid::from16(kHidService));
  const int mouse = db.find_characteristic(Uuid::from16(kBootMouseInput), Uuid::from16(kHidService));
  if (keyboard < 0 && mouse < 0) return false;
  record.route_count = 0;
  int route_characteristic[2] = {-1, -1};
  if (keyboard >= 0) {
    Route route;
    route.value_handle = db.characteristics[keyboard].value_handle;
    route.keyboard = true;
    route.keyboard_decoder.init(boot_keyboard());
    route_characteristic[record.route_count] = keyboard;
    record.routes[record.route_count++] = route;
  }
  if (mouse >= 0) {
    Route route;
    route.value_handle = db.characteristics[mouse].value_handle;
    route.pointer_decoder.init(boot_mouse());
    route_characteristic[record.route_count] = mouse;
    record.routes[record.route_count++] = route;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    if (keyboard >= 0) record.keyboard = UniquePointer<BluetoothHidKeyboard>::make(allocator_);
    // (the boot keyboard's LEDs: its output report characteristic, one byte)
    const int leds = keyboard >= 0 ? db.find_characteristic(Uuid::from16(kBootKeyboardOutput), Uuid::from16(kHidService)) : -1;
    if (record.keyboard && leds >= 0 && (db.characteristics[leds].properties & (gatt::kPropWrite | gatt::kPropWriteWithoutResponse))) {
      record.keyboard->set_led_report(boot_keyboard_leds(), false);
      record.led_characteristic = leds;
      record.led_with_response = !(db.characteristics[leds].properties & gatt::kPropWriteWithoutResponse);
    }
    if (mouse >= 0) {
      record.mouse = UniquePointer<BluetoothHidMouse>::make(allocator_);
      if (record.mouse) record.mouse->configure(false, 0, 0);
    }
  }
  const int protocol = db.find_characteristic(Uuid::from16(kProtocolMode), Uuid::from16(kHidService));
  if (protocol >= 0) {
    const uint8_t boot = 0;
    remote.write(protocol, ConstByteView(&boot, 1), false);
  }
  uint32_t subscribed = 0;
  for (uint32_t i = 0; i < record.route_count; ++i)
    if (remote.subscribe(route_characteristic[i], false, this) == AttStatus::Ok) ++subscribed;
  return subscribed > 0;
}

void HidOverGatt::on_notification(IBluetoothRemote& remote, uint16_t value_handle, ConstByteView value, bool) {
  kernel::ScopedMutex guard(mutex_);
  Record* record = record_for(remote.id());
  if (!record || record->gone) return;
  for (uint32_t i = 0; i < record->route_count; ++i) {
    Route& route = record->routes[i];
    if (route.value_handle != value_handle) continue;
    if (route.pad) {
      if (!record->channel) return;
      uint8_t report[HidPadChannel::kMaxReport];
      uint32_t at = 0;
      if (route.report_id != 0) report[at++] = route.report_id;
      const ConstByteView kept = value.at_most(sizeof report - at);
      ByteView(report).subview(at, kept.size()).copy_from(kept);
      record->channel->deliver(ConstByteView(report).first(at + kept.size()));
    } else if (route.keyboard) {
      hid::KeyboardState state;
      if (record->keyboard && route.keyboard_decoder.decode(value, &state)) record->keyboard->deliver(state);
    } else if (route.consumer) {
      hid::KeyboardState state;
      if (record->keyboard && route.consumer_decoder.decode(value, &state)) record->keyboard->deliver_consumer(state);
    } else {
      MouseEvent event;
      if (record->mouse && route.pointer_decoder.decode(value, &event)) record->mouse->deliver(event);
    }
    return;
  }
}

void HidOverGatt::detach(IBluetoothRemote& remote) {
  kernel::ScopedMutex guard(mutex_);
  Record* record = record_for(remote.id());
  if (!record) return;
  record->gone = true;
  if (record->channel) record->channel->detach();   // (the pad leaves its slot; nothing calls the link from now on)
}

uint32_t HidOverGatt::poll(IInputSink& sink) {
  uint32_t changes = 0;
  kernel::ScopedMutex guard(mutex_);
  for (Record& r : records_) {
    if (!r.used || (!r.ready && !r.gone)) continue;
    if (r.gone) {
      if (r.keyboard_added && r.keyboard) { r.keyboard->release_all(); sink.remove_keyboard(r.keyboard.get()); }
      if (r.mouse_added && r.mouse) { r.mouse->release_all(); sink.remove_mouse(r.mouse.get()); }
      if (r.keyboard_added || r.mouse_added) {
        char text[96];
        uint32_t at = 0;
        for (const char* p = r.label; *p && at + 1 < sizeof text; ++p) text[at++] = *p;
        for (const char* p = ": disconnected"; *p && at + 1 < sizeof text; ++p) text[at++] = *p;
        sink.notify(StringView(text, at));
        ++changes;
      }
      r.clear();
      continue;
    }
    if (r.keyboard && !r.keyboard_added) r.keyboard_added = sink.add_keyboard(r.keyboard.get());
    if (r.mouse && !r.mouse_added) r.mouse_added = sink.add_mouse(r.mouse.get());
    if ((r.keyboard_added || r.mouse_added) && !r.announced) {
      r.announced = true;
      char text[96];
      uint32_t at = 0;
      for (const char* p = r.label; *p && at + 1 < sizeof text; ++p) text[at++] = *p;
      for (const char* p = ": connected"; *p && at + 1 < sizeof text; ++p) text[at++] = *p;
      sink.notify(StringView(text, at));
      ++changes;
    }
  }
  return changes;
}

void HidOverGatt::detach_all(IInputSink& sink) {
  {
    kernel::ScopedMutex guard(mutex_);
    for (Record& r : records_)
      if (r.used) r.gone = true;
  }
  poll(sink);
}

}  // namespace hardware
