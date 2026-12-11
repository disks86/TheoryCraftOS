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
#include "SmartCard/Ccid.hpp"
#include "Hardware/Bus/Usb/UsbDescriptors.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/ByteStream.hpp"

namespace smartcard {

using hardware::IUsbHostController;

namespace {
constexpr uint8_t kClassCcid = 0x0B, kClassVendor = 0xFF, kDescriptorCcid = 0x21;
constexpr uint8_t kTransferBulk = 2, kTransferInterrupt = 3;
constexpr uint8_t kRequestAbort = 0x01;
constexpr uint32_t kHeader = 10;
constexpr uint32_t kMaxStaleReplies = 8;

uint32_t get_le32(ConstByteView d, uint64_t at) { return d[at] | (d[at + 1] << 8) | (d[at + 2] << 16) | (uint32_t{d[at + 3]} << 24); }

void copy_text(char* out, uint64_t size, StringView text) {
  uint64_t n = 0;
  for (char c : text) {
    if (n + 1 >= size) break;
    out[n++] = c;
  }
  out[n] = 0;
}

// The short APDU forms (ISO 7816-4 5.1): whether `command` is an extended one.
bool is_extended(ConstByteView command) { return command.size() > 5 && command[4] == 0; }
}  // namespace

bool parse_ccid_descriptor(ConstByteView d, CcidDescriptor* out) {
  *out = CcidDescriptor();
  if (d.size() < 54 || d[0] < 54 || d[1] != kDescriptorCcid) [[unlikely]] return false;
  CcidDescriptor c;
  c.version = static_cast<uint16_t>(d[2] | (d[3] << 8));
  c.max_slot_index = d[4];
  c.voltage_support = d[5];
  c.protocols = get_le32(d, 6);
  c.default_clock_khz = get_le32(d, 10);
  c.maximum_clock_khz = get_le32(d, 14);
  c.clocks_supported = d[18];
  c.data_rate = get_le32(d, 19);
  c.max_data_rate = get_le32(d, 23);
  c.data_rates_supported = d[27];
  c.max_ifsd = get_le32(d, 28);
  c.synch_protocols = get_le32(d, 32);
  c.mechanical = get_le32(d, 36);
  c.features = get_le32(d, 40);
  c.max_message_length = get_le32(d, 44);
  c.class_get_response = d[48];
  c.class_envelope = d[49];
  c.lcd_layout = static_cast<uint16_t>(d[50] | (d[51] << 8));
  c.pin_support = d[52];
  c.max_busy_slots = d[53];
  if ((c.protocols & 3) == 0) [[unlikely]] return false;
  if (c.max_message_length < kHeader + 5) [[unlikely]] return false;
  if ((c.voltage_support & 7) == 0 && !(c.features & ccid_feature::kAutoVoltage)) [[unlikely]] return false;
  const uint32_t level = c.level();
  // (no level bit: character level, which this host does not drive; more than one: not valid)
  if (level != ccid_feature::kTpdu && level != ccid_feature::kShortApdu && level != ccid_feature::kExtendedApdu) [[unlikely]] return false;
  *out = c;
  return true;
}

bool find_ccid_function(ConstByteView configuration, CcidFunction* out) {
  *out = CcidFunction();
  hardware::UsbDescriptorWalker walker(configuration);
  ConstByteView d;
  hardware::UsbConfigurationInfo config;
  if (!walker.next(&d) || !hardware::parse_usb_configuration(d, &config)) [[unlikely]] return false;
  CcidFunction f;
  bool in_candidate = false, have_descriptor = false;
  auto complete = [&]() { return have_descriptor && f.bulk_in && f.bulk_out; };
  while (walker.next(&d)) {
    const uint8_t type = hardware::usb_descriptor_type(d);
    hardware::UsbInterfaceInfo interface;
    hardware::UsbEndpointInfo endpoint;
    if (type == hardware::kUsbDescriptorInterface && hardware::parse_usb_interface(d, &interface)) {
      if (complete()) break;
      in_candidate = interface.alternate_setting == 0 && (interface.device_class == kClassCcid || interface.device_class == kClassVendor);
      have_descriptor = false;
      f = CcidFunction();
      f.configuration = config.value;
      f.interface_number = interface.number;
    } else if (in_candidate && type == kDescriptorCcid && !have_descriptor) {
      have_descriptor = parse_ccid_descriptor(d, &f.descriptor);
    } else if (in_candidate && type == hardware::kUsbDescriptorEndpoint && hardware::parse_usb_endpoint(d, &endpoint)) {
      if (endpoint.transfer_type() == kTransferBulk && endpoint.is_in() && !f.bulk_in) f.bulk_in = endpoint.address, f.bulk_in_max_packet = endpoint.max_packet;
      else if (endpoint.transfer_type() == kTransferBulk && !endpoint.is_in() && !f.bulk_out) f.bulk_out = endpoint.address, f.bulk_out_max_packet = endpoint.max_packet;
      else if (endpoint.transfer_type() == kTransferInterrupt && endpoint.is_in() && !f.interrupt_in)
        f.interrupt_in = endpoint.address, f.interrupt_max_packet = endpoint.max_packet, f.interrupt_interval = endpoint.interval;
    }
  }
  if (!complete() || f.bulk_in_max_packet == 0 || f.bulk_out_max_packet == 0) [[unlikely]] return false;
  *out = f;
  return true;
}

uint32_t build_ccid_message(uint8_t type, uint8_t slot, uint8_t sequence, uint8_t p1, uint8_t p2, uint8_t p3, ConstByteView data, ByteView out) {
  if (data.size() > out.size() || out.size() - data.size() < kHeader || data.size() > 0xFFFFFFFFu) [[unlikely]] return 0;
  ByteWriter w(out);
  w.u8(type);
  w.le32(static_cast<uint32_t>(data.size()));
  w.u8(slot);
  w.u8(sequence);
  w.u8(p1);
  w.u8(p2);
  w.u8(p3);
  w.bytes(data);
  return w.ok() ? static_cast<uint32_t>(w.position()) : 0;
}

bool parse_ccid_reply(ConstByteView message, CcidReply* out) {
  *out = CcidReply();
  ByteReader r(message);
  CcidReply c;
  c.type = r.u8();
  const uint32_t length = r.le32();
  c.slot = r.u8();
  c.sequence = r.u8();
  c.status = r.u8();
  c.error = r.u8();
  c.specific = r.u8();
  if (!r.ok() || r.remaining() != length) [[unlikely]] return false;
  if (c.type < ccid_message::kDataBlock || c.type > ccid_message::kDataRateAndClock) [[unlikely]] return false;
  c.data = r.rest();
  *out = c;
  return true;
}

bool parse_ccid_notification(ConstByteView message, uint32_t slots, uint32_t* present, uint32_t* changed, int32_t* hardware_error_slot) {
  *present = *changed = 0;
  *hardware_error_slot = -1;
  if (message.empty()) [[unlikely]] return false;
  if (message[0] == ccid_message::kHardwareError) {
    if (message.size() < 4) [[unlikely]] return false;
    *hardware_error_slot = message[1];
    return true;
  }
  if (message[0] != ccid_message::kNotifySlotChange) [[unlikely]] return false;
  // bmSlotICCState: two bits per slot (bit 0 present, bit 1 changed), slot 0 in the low bits of the first byte.
  const uint32_t needed = 1 + (slots * 2 + 7) / 8;
  if (message.size() < needed) [[unlikely]] return false;
  for (uint32_t s = 0; s < slots && s < 32; ++s) {
    const uint8_t bits = static_cast<uint8_t>(message[1 + s / 4] >> ((s % 4) * 2));
    *present |= uint32_t(bits & 1) << s;
    *changed |= uint32_t((bits >> 1) & 1) << s;
  }
  return true;
}

// --- the device --------------------------------------------------------------------------------------------------------------------------

bool CcidDevice::is_ccid(IUsbHostController& host, uint32_t port, uint8_t* interface_number) {
  uint8_t config[1024];
  uint16_t length = 0;
  if (!host.configuration_descriptor(port, ByteView(config), &length)) return false;
  CcidFunction f;
  if (!find_ccid_function(ConstByteView(config).at_most(length), &f)) return false;
  if (interface_number) *interface_number = f.interface_number;
  return true;
}

UniquePointer<CcidDevice> CcidDevice::open_device(IUsbHostController& host, uint32_t port, allocators::IAllocator& allocator) {
  hardware::UsbDeviceDescriptor device;
  if (!host.device_descriptor(port, &device)) return UniquePointer<CcidDevice>();
  uint8_t config[1024];
  uint16_t length = 0;
  if (!host.configuration_descriptor(port, ByteView(config), &length)) return UniquePointer<CcidDevice>();
  CcidFunction f;
  if (!find_ccid_function(ConstByteView(config).at_most(length), &f)) return UniquePointer<CcidDevice>();
  UniquePointer<CcidDevice> reader = UniquePointer<CcidDevice>::make(allocator, host, port, f, allocator);
  if (!reader || !reader->initialize()) [[unlikely]] return UniquePointer<CcidDevice>();
  return reader;
}

CcidDevice::CcidDevice(IUsbHostController& host, uint32_t port, const CcidFunction& function, allocators::IAllocator& allocator)
    : host_(host), port_(port), function_(function), allocator_(allocator), generation_(host.port_generation(port)) {}

CcidDevice::~CcidDevice() { release_view(allocator_, buffer_); }

void CcidDevice::read_strings() {
  hardware::UsbDeviceDescriptor device;
  if (!host_.device_descriptor(port_, &device)) return;
  const uint16_t vendor = device.vendor_id, product = device.product_id, release = device.device_version;
  const uint8_t indices[3] = {device.manufacturer_string, device.product_string, device.serial_string};
  char* targets[3] = {info_.vendor, info_.ifd_type, info_.serial};
  uint16_t language = 0x0409;
  uint8_t raw[256];
  if (host_.control_in(port_, 0x80, 6, 0x0300, 0, ByteView(raw).first(4)) && raw[0] >= 4 && raw[1] == 3) language = static_cast<uint16_t>(raw[2] | (raw[3] << 8));
  for (uint32_t i = 0; i < 3; ++i) {
    if (!indices[i]) continue;
    if (!host_.control_in(port_, 0x80, 6, static_cast<uint16_t>(0x0300 | indices[i]), language, ByteView(raw))) continue;
    const uint32_t bytes = raw[0];
    if (bytes < 2 || raw[1] != 3) continue;
    // UTF-16LE: kept as ASCII (anything else becomes '?').
    uint32_t n = 0;
    for (uint32_t at = 2; at + 1 < bytes && n + 1 < 64; at += 2) {
      const uint16_t c = static_cast<uint16_t>(raw[at] | (raw[at + 1] << 8));
      targets[i][n++] = c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '?';
    }
    while (n > 0 && targets[i][n - 1] == ' ') --n;
    targets[i][n] = 0;
  }
  const char hex[] = "0123456789ABCDEF";
  if (!info_.vendor[0]) {
    char text[] = "USB 0000";
    for (int k = 0; k < 4; ++k) text[4 + k] = hex[(vendor >> (12 - 4 * k)) & 15];
    copy_text(info_.vendor, sizeof info_.vendor, StringView(text));
  }
  if (!info_.ifd_type[0]) {
    char text[] = "CCID Reader 0000";
    for (int k = 0; k < 4; ++k) text[12 + k] = hex[(product >> (12 - 4 * k)) & 15];
    copy_text(info_.ifd_type, sizeof info_.ifd_type, StringView(text));
  }
  // The name: "Vendor Product", or the product alone when it already names the vendor.
  const StringView v(info_.vendor), p(info_.ifd_type);
  uint64_t n = 0;
  auto put = [&](StringView s) {
    for (char c : s)
      if (n + 1 < sizeof name_) name_[n++] = c;
  };
  if (!p.starts_with(v)) {
    put(v);
    put(StringView(" "));
  }
  put(p);
  name_[n] = 0;
  info_.ifd_version = uint32_t{release} << 16;
}

bool CcidDevice::initialize() {
  const CcidDescriptor& d = function_.descriptor;
  if (!host_.set_configuration(port_, function_.configuration)) [[unlikely]] return false;
  if (!host_.start_bulk_endpoint(port_, function_.bulk_out, function_.bulk_out_max_packet) ||
      !host_.start_bulk_endpoint(port_, function_.bulk_in, function_.bulk_in_max_packet)) [[unlikely]]
    return false;
  if (function_.interrupt_in &&
      !host_.start_interrupt_in(port_, function_.interrupt_in, function_.interrupt_max_packet, function_.interrupt_interval))
    function_.interrupt_in = 0;   // (presence is then asked for)
  uint32_t size = d.max_message_length < kMaxMessage ? d.max_message_length : kMaxMessage;
  const uint32_t packet = function_.bulk_in_max_packet;
  size = (size + packet - 1) / packet * packet;     // (a read of whole packets: a full last packet still ends it)
  if (size > kMaxMessage) size = kMaxMessage;
  buffer_ = allocate_dma_view<uint8_t>(allocator_, size, kMaxMessage);
  if (buffer_.empty()) [[unlikely]] return false;
  read_strings();
  info_.channel_id = (kReaderTypeUsb << 16) | (port_ & 0xFFFF);
  info_.device_type = kReaderTypeUsb;
  info_.async_protocols = d.protocols & 3;
  info_.sync_protocols = d.synch_protocols;
  info_.default_clock_khz = d.default_clock_khz;
  info_.max_clock_khz = d.maximum_clock_khz;
  info_.default_data_rate = d.data_rate;
  info_.max_data_rate = d.max_data_rate;
  info_.max_ifsd = d.max_ifsd;
  info_.characteristics = (d.mechanical & 2 ? 2 : 0) | (d.mechanical & 4 ? 4 : 0);
  info_.user_auth_device = d.pin_support & 3 ? 1 : 0;
  info_.voltages = d.voltage_support;
  slot_count_ = d.max_slot_index + 1u > kMaxSlots ? kMaxSlots : d.max_slot_index + 1u;
  for (uint32_t s = 0; s < slot_count_; ++s) {
    slots_[s] = UniquePointer<CcidSlot>::make(allocator_, *this, static_cast<uint8_t>(s));
    if (!slots_[s]) [[unlikely]] return false;
  }
  // What is in the slots now (the interrupt endpoint reports changes only).
  for (uint32_t s = 0; s < slot_count_; ++s) {
    CcidReply reply;
    ByteBuffer data(allocator_);
    if (command(ccid_message::kGetSlotStatus, static_cast<uint8_t>(s), 0, 0, 0, ConstByteView(), &reply, &data) != scard::kSuccess) [[unlikely]] return false;
    slots_[s]->present_ = reply.icc_status() != 2;
    slots_[s]->active_ = false;
  }
  return true;
}

void CcidDevice::poll() {
  if (!function_.interrupt_in || !connected()) return;
  uint8_t message[64];
  uint16_t length = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (!host_.poll_interrupt_in(port_, function_.interrupt_in, ByteView(message), &length)) return;
    uint32_t present = 0, changed = 0;
    int32_t error_slot = -1;
    if (!parse_ccid_notification(ConstByteView(message).first(length), slot_count_, &present, &changed, &error_slot)) continue;
    if (error_slot >= 0) {
      // A hardware error (overcurrent): the card of that slot is off now.
      if (static_cast<uint32_t>(error_slot) < slot_count_) slots_[error_slot]->active_ = false;
      continue;
    }
    for (uint32_t s = 0; s < slot_count_; ++s) slots_[s]->note_presence((present >> s) & 1, (changed >> s) & 1);
  }
}

bool CcidDevice::abort(uint8_t slot, uint8_t sequence) {
  // CCID 5.3.1: the class request ABORT (wValue: bSeq << 8 | bSlot), then PC_to_RDR_Abort with the same slot and sequence; the reader
  // answers the second with a SlotStatus.
  if (!host_.control_out(port_, 0x21, kRequestAbort, static_cast<uint16_t>((sequence << 8) | slot), function_.interface_number)) [[unlikely]] return false;
  (void)host_.reset_bulk_endpoint(port_, function_.bulk_in);
  (void)host_.reset_bulk_endpoint(port_, function_.bulk_out);
  const uint32_t n = build_ccid_message(ccid_message::kAbort, slot, sequence, 0, 0, 0, ConstByteView(), buffer_);
  uint32_t moved = 0;
  if (!host_.bulk_transfer(port_, function_.bulk_out, buffer_.first(n), &moved)) [[unlikely]] return false;
  for (uint32_t i = 0; i < kMaxStaleReplies; ++i) {
    if (!host_.bulk_transfer(port_, function_.bulk_in, buffer_, &moved)) [[unlikely]] return false;
    CcidReply reply;
    if (parse_ccid_reply(ConstByteView(buffer_).first(moved), &reply) && reply.type == ccid_message::kSlotStatus && reply.sequence == sequence &&
        reply.slot == slot)
      return true;
  }
  return false;
}

uint32_t CcidDevice::command(uint8_t type, uint8_t slot, uint8_t p1, uint8_t p2, uint8_t p3, ConstByteView payload, CcidReply* reply, ByteBuffer* data) {
  kernel::ScopedMutex lock(mutex_);
  if (!connected()) [[unlikely]] return scard::kReaderUnavailable;
  const uint8_t sequence = sequence_++;
  const uint32_t n = build_ccid_message(type, slot, sequence, p1, p2, p3, payload, buffer_);
  if (n == 0) [[unlikely]] return scard::kInsufficientBuffer;
  uint32_t moved = 0;
  if (!host_.bulk_transfer(port_, function_.bulk_out, buffer_.first(n), &moved) || moved != n) [[unlikely]] {
    if (!connected()) return scard::kReaderUnavailable;
    (void)abort(slot, sequence);
    return scard::kCommError;
  }
  for (uint32_t stale = 0; stale < kMaxStaleReplies;) {
    if (!host_.bulk_transfer(port_, function_.bulk_in, buffer_, &moved)) [[unlikely]] {
      if (!connected()) return scard::kReaderUnavailable;
      (void)abort(slot, sequence);
      return scard::kCommError;
    }
    CcidReply r;
    if (!parse_ccid_reply(ConstByteView(buffer_).first(moved), &r) || r.sequence != sequence || r.slot != slot) {
      ++stale;   // (an answer to an earlier, abandoned command, or noise: read on)
      continue;
    }
    if (r.command_status() == 2) continue;   // time extension: the answer comes later
    if (!data->append(r.data)) [[unlikely]] return scard::kNoMemory;
    *reply = r;
    reply->data = ConstByteView();
    return scard::kSuccess;
  }
  return scard::kCommError;
}

// --- a slot ------------------------------------------------------------------------------------------------------------------------------

CcidSlot::CcidSlot(CcidDevice& device, uint8_t slot) : device_(device), slot_(slot) {}

StringView CcidSlot::name() const { return device_.name(); }
const ReaderInfo& CcidSlot::info() const { return device_.info(); }
bool CcidSlot::connected() const { return device_.connected(); }

void CcidSlot::note_presence(bool present, bool changed) {
  if (present != present_) {
    __atomic_add_fetch(&events_, 1, __ATOMIC_ACQ_REL);
  } else if (changed) {
    // Out and in again (or in and out) between two notifications: both events.
    __atomic_add_fetch(&events_, 2, __ATOMIC_ACQ_REL);
  } else {
    return;
  }
  present_ = present;
  active_ = false;
}

bool CcidSlot::card_present() {
  if (!device_.connected()) return false;
  if (device_.has_notifications()) {
    device_.poll();
    return present_;
  }
  CcidReply reply;
  ByteBuffer data(device_.allocator_);
  if (device_.command(ccid_message::kGetSlotStatus, slot_, 0, 0, 0, ConstByteView(), &reply, &data) != scard::kSuccess) return false;
  const bool present = reply.icc_status() != 2;
  const bool was_active = active_;
  note_presence(present, false);
  // A card that is still there but no longer active was taken out and put back between two looks (or lost its power): an event too.
  if (present && was_active && reply.icc_status() == 1) note_presence(true, true);
  return present_;
}

uint32_t CcidSlot::power_off() {
  CcidReply reply;
  ByteBuffer data(device_.allocator_);
  const uint32_t status = device_.command(ccid_message::kIccPowerOff, slot_, 0, 0, 0, ConstByteView(), &reply, &data);
  active_ = false;
  parameters_ = CardParameters();
  if (status != scard::kSuccess) [[unlikely]] return status;
  return reply.command_status() == 0 ? scard::kSuccess : scard::kCommError;
}

uint32_t CcidSlot::power_on(bool warm, Atr* atr) {
  if (warm || active_) (void)power_off();
  const CcidDescriptor& d = device_.descriptor();
  // The classes to try (ISO 7816-3 6.2.4): from the lowest voltage the reader has up, unless it selects one itself.
  uint8_t selects[3];
  uint8_t class_bits[3];
  uint32_t count = 0;
  if (d.features & ccid_feature::kAutoVoltage) {
    selects[count] = 0, class_bits[count++] = 0;
  } else {
    if (d.voltage_support & 4) selects[count] = 3, class_bits[count++] = 4;   // 1.8 V, class C
    if (d.voltage_support & 2) selects[count] = 2, class_bits[count++] = 2;   // 3 V, class B
    if (d.voltage_support & 1) selects[count] = 1, class_bits[count++] = 1;   // 5 V, class A
  }
  uint32_t result = scard::kUnresponsiveCard;
  for (uint32_t i = 0; i < count; ++i) {
    CcidReply reply;
    ByteBuffer data(device_.allocator_);
    const uint32_t status = device_.command(ccid_message::kIccPowerOn, slot_, selects[i], 0, 0, ConstByteView(), &reply, &data);
    if (status != scard::kSuccess) [[unlikely]] return status;
    if (reply.icc_status() == 2) {
      note_presence(false, false);
      return scard::kNoSmartcard;
    }
    if (reply.command_status() != 0) {
      // Mute at this voltage, or an ATR the reader could not read: off, and the next class.
      (void)power_off();
      if (reply.error == ccid_error::kIccClassNotSupported || reply.error == ccid_error::kIccMute) continue;
      result = scard::kUnresponsiveCard;
      continue;
    }
    Atr parsed;
    if (!parse_atr(data.view(), &parsed)) {
      (void)power_off();
      return scard::kUnresponsiveCard;
    }
    if (class_bits[i] && parsed.class_indicator && !(parsed.class_indicator & class_bits[i]) && i + 1 < count) {
      (void)power_off();   // the card names the classes it takes; this is not one of them
      continue;
    }
    atr_ = parsed;
    *atr = parsed;
    active_ = true;
    parameters_ = CardParameters();
    parameters_.guard_time = parsed.extra_guard_time;
    parameters_.wi = parsed.wi;
    parameters_.bwi = parsed.bwi, parameters_.cwi = parsed.cwi;
    parameters_.ifsc = parsed.ifsc;
    parameters_.crc = parsed.crc;
    parameters_.clock_khz = d.default_clock_khz;
    return scard::kSuccess;
  }
  return result;
}

uint32_t CcidSlot::parameters_message(uint32_t protocol, uint8_t ta1, uint8_t out[7], uint32_t* length) const {
  const uint8_t convention = atr_.inverse_convention ? 2 : 0;
  if (protocol == kProtocolT0) {
    out[0] = ta1, out[1] = convention, out[2] = atr_.extra_guard_time, out[3] = atr_.wi, out[4] = 0;
    *length = 5;
  } else {
    out[0] = ta1, out[1] = static_cast<uint8_t>(0x10 | convention | (atr_.crc ? 1 : 0)), out[2] = atr_.extra_guard_time;
    out[3] = static_cast<uint8_t>((atr_.bwi << 4) | atr_.cwi), out[4] = 0, out[5] = atr_.ifsc, out[6] = 0;
    *length = 7;
  }
  return scard::kSuccess;
}

uint32_t CcidSlot::set_protocol(uint32_t protocol) {
  if (!active_) [[unlikely]] return scard::kNotReady;
  if ((protocol != kProtocolT0 && protocol != kProtocolT1) || !(atr_.protocols & protocol) || !(device_.descriptor().protocols & (protocol == kProtocolT1 ? 2 : 1)))
    [[unlikely]]
    return scard::kProtoMismatch;
  const CcidDescriptor& d = device_.descriptor();
  const uint8_t t = protocol == kProtocolT1 ? 1 : 0;
  uint8_t ta1 = 0x11;
  if (atr_.specific_mode) {
    if (atr_.specific_protocol != t) [[unlikely]] return scard::kProtoMismatch;
    ta1 = atr_.implicit_parameters ? 0x11 : atr_.ta1;
  } else {
    // The card's rate if the reader can run it.
    const uint32_t rate = baud_rate(atr_.ta1, d.default_clock_khz);
    const bool runnable = atr_.ta1_present && rate != 0 && (d.max_data_rate == 0 || rate <= d.max_data_rate) &&
                          d.default_clock_khz <= fi_max_clock_khz(atr_.ta1 >> 4);
    if (runnable) ta1 = atr_.ta1;
    const bool reader_negotiates = (d.features & (ccid_feature::kAutoPps | ccid_feature::kAutoParameters)) || d.level() != ccid_feature::kTpdu;
    if (!reader_negotiates && (ta1 != 0x11 || t != atr_.first_protocol)) {
      // PPS from the host (ISO 7816-3 9.2), as a transfer of raw bytes.
      uint8_t request[4];
      const uint32_t n = build_pps_request(t, ta1, ByteView(request));
      CcidReply reply;
      ByteBuffer data(device_.allocator_);
      uint32_t status = device_.command(ccid_message::kXfrBlock, slot_, 0, 4, 0, ConstByteView(request, n), &reply, &data);   // (wLevelParameter: the answer's length)
      uint8_t accepted = 0x11;
      if (status != scard::kSuccess) [[unlikely]] return status;
      if (reply.command_status() != 0 || !check_pps_response(ConstByteView(request, n), data.view(), &accepted)) {
        // Refused: the card must be reset and is then run at the defaults, in the protocol it offers first.
        Atr again;
        status = power_on(true, &again);
        if (status != scard::kSuccess) [[unlikely]] return status;
        if (t != atr_.first_protocol) [[unlikely]] return scard::kProtoMismatch;
        accepted = 0x11;
      }
      ta1 = accepted;
    }
  }
  uint8_t message[7];
  uint32_t length = 0;
  (void)parameters_message(protocol, ta1, message, &length);
  CcidReply reply;
  ByteBuffer data(device_.allocator_);
  uint32_t status = device_.command(ccid_message::kSetParameters, slot_, t, 0, 0, ConstByteView(message, length), &reply, &data);
  if (status != scard::kSuccess) [[unlikely]] return status;
  if (reply.command_status() != 0) {
    // bError 0: the reader takes no parameters from the host (it set them itself); otherwise it refused one.
    if (reply.error != ccid_error::kCmdNotSupported) [[unlikely]] return scard::kProtoMismatch;
  }
  // What the reader runs now.
  data.clear();
  status = device_.command(ccid_message::kGetParameters, slot_, 0, 0, 0, ConstByteView(), &reply, &data);
  if (status == scard::kSuccess && reply.command_status() == 0 && data.size() >= 5) {
    ta1 = data.view()[0];
    if (reply.specific == 1 && protocol != kProtocolT1) [[unlikely]] return scard::kProtoMismatch;
  }
  parameters_.protocol = protocol;
  parameters_.ta1 = ta1;
  if (protocol == kProtocolT1) {
    const uint32_t max_ifsd = d.max_ifsd ? d.max_ifsd : 32;
    const uint8_t ifsd = static_cast<uint8_t>(max_ifsd > 254 ? 254 : max_ifsd);
    t1_.reset(atr_.ifsc, ifsd, atr_.crc);
    parameters_.ifsd = ifsd;
    if (d.level() == ccid_feature::kTpdu && !(d.features & ccid_feature::kAutoIfsd) && !suppress_ifs_) {
      status = t1_.negotiate_ifsd(*this);
      if (status != scard::kSuccess) [[unlikely]] return status;
    }
  }
  return scard::kSuccess;
}

LinkResult CcidSlot::exchange(ConstByteView block, ByteView reply, uint32_t* length, uint8_t wtx) {
  *length = 0;
  CcidReply r;
  ByteBuffer data(device_.allocator_);
  const uint32_t status = device_.command(ccid_message::kXfrBlock, slot_, wtx, 0, 0, block, &r, &data);
  if (status != scard::kSuccess) [[unlikely]] return status == scard::kCommError ? LinkResult::BadBlock : LinkResult::Failed;
  if (r.icc_status() == 2) [[unlikely]] {
    note_presence(false, false);
    return LinkResult::Failed;
  }
  if (r.command_status() != 0) {
    if (r.error == ccid_error::kXfrParityError || r.error == ccid_error::kXfrOverrun || r.error == ccid_error::kIccMute) return LinkResult::BadBlock;
    return LinkResult::Failed;
  }
  if (data.size() > reply.size()) [[unlikely]] return LinkResult::BadBlock;
  (void)reply.copy_from(data.view());
  *length = static_cast<uint32_t>(data.size());
  return LinkResult::Ok;
}

uint32_t CcidSlot::transmit_t0_tpdu(ConstByteView command, ByteBuffer* response) {
  // T=0 carries a header of five bytes (ISO 7816-3 12.1): case 1 gets P3 = 0, case 4 is sent as case 3 (the card then says 61xx and the
  // application asks with GET RESPONSE, as on Windows). Extended APDUs have no T=0 form here (an application uses ENVELOPE).
  if (command.size() < 4 || is_extended(command)) [[unlikely]] return scard::kInvalidParameter;
  uint8_t header[5];
  ConstByteView send = command;
  if (command.size() == 4) {
    for (uint32_t i = 0; i < 4; ++i) header[i] = command[i];
    header[4] = 0;
    send = ConstByteView(header, 5);
  } else if (command.size() > 5) {
    const uint32_t lc = command[4];
    if (command.size() == 6u + lc) send = command.first(5 + lc);           // case 4S: Le dropped
    else if (command.size() != 5u + lc) [[unlikely]] return scard::kInvalidParameter;
  }
  CcidReply reply;
  const uint32_t status = device_.command(ccid_message::kXfrBlock, slot_, 0, 0, 0, send, &reply, response);
  if (status != scard::kSuccess) [[unlikely]] return status;
  if (reply.icc_status() == 2) [[unlikely]] return scard::kRemovedCard;
  if (reply.command_status() != 0) [[unlikely]] return reply.error == ccid_error::kIccMute ? scard::kUnresponsiveCard : scard::kCommError;
  if (response->size() < 2) [[unlikely]] return scard::kCommError;
  return scard::kSuccess;
}

uint32_t CcidSlot::transmit_apdu_level(ConstByteView command, ByteBuffer* response) {
  const CcidDescriptor& d = device_.descriptor();
  if (d.level() == ccid_feature::kShortApdu && is_extended(command)) [[unlikely]] return scard::kInvalidParameter;
  const uint64_t chunk = (d.max_message_length < CcidDevice::kMaxMessage ? d.max_message_length : CcidDevice::kMaxMessage) - kHeader;
  CcidReply reply;
  uint64_t offset = 0;
  // The command, in parts when it is longer than a message holds (wLevelParameter 1: begins, 3: continues, 2: ends).
  do {
    const uint64_t left = command.size() - offset;
    const bool first = offset == 0, last = left <= chunk;
    const uint16_t level = first && last ? 0 : first ? 1 : last ? 2 : 3;
    ByteBuffer ignored(device_.allocator_);
    ByteBuffer* sink = last ? response : &ignored;
    const uint32_t status = device_.command(ccid_message::kXfrBlock, slot_, 0, static_cast<uint8_t>(level), static_cast<uint8_t>(level >> 8),
                                            command.subview(offset, last ? left : chunk), &reply, sink);
    if (status != scard::kSuccess) [[unlikely]] return status;
    if (reply.icc_status() == 2) [[unlikely]] return scard::kRemovedCard;
    if (reply.command_status() != 0) [[unlikely]] return reply.error == ccid_error::kIccMute ? scard::kUnresponsiveCard : scard::kCommError;
    offset += last ? left : chunk;
  } while (offset < command.size());
  // The response, in parts while the reader says more follows (bChainParameter 1 or 3): ask with wLevelParameter 0x10.
  for (uint32_t parts = 0; reply.specific == 1 || reply.specific == 3; ++parts) {
    if (parts > 65536 / 16 || response->size() > T1Protocol::kMaxResponse) [[unlikely]] return scard::kCommError;
    const uint32_t status = device_.command(ccid_message::kXfrBlock, slot_, 0, 0x10, 0, ConstByteView(), &reply, response);
    if (status != scard::kSuccess) [[unlikely]] return status;
    if (reply.command_status() != 0) [[unlikely]] return scard::kCommError;
  }
  if (response->size() < 2) [[unlikely]] return scard::kCommError;
  return scard::kSuccess;
}

uint32_t CcidSlot::transmit(ConstByteView command, ByteBuffer* response) {
  response->clear();
  if (!active_) [[unlikely]] return present_ ? scard::kUnpoweredCard : scard::kRemovedCard;
  if (command.size() < 4) [[unlikely]] return scard::kInvalidParameter;
  if (device_.descriptor().level() != ccid_feature::kTpdu) return transmit_apdu_level(command, response);
  if (parameters_.protocol == kProtocolT1) {
    const uint32_t status = t1_.transceive(*this, command, response);
    if (status == scard::kCommError && !present_) return scard::kRemovedCard;
    return status;
  }
  if (parameters_.protocol == kProtocolT0) return transmit_t0_tpdu(command, response);
  return scard::kProtoMismatch;
}

uint32_t CcidSlot::eject() {
  if (!(device_.descriptor().mechanical & 2)) return scard::kUnsupportedFeature;
  CcidReply reply;
  ByteBuffer data(device_.allocator_);
  const uint32_t status = device_.command(ccid_message::kMechanical, slot_, 2 /* eject */, 0, 0, ConstByteView(), &reply, &data);
  if (status != scard::kSuccess) [[unlikely]] return status;
  active_ = false;
  return reply.command_status() == 0 ? scard::kSuccess : scard::kCommError;
}

uint32_t CcidSlot::secure(uint8_t operation, ConstByteView structure, bool modify, ByteBuffer* out) {
  // PC/SC part 10 PIN_VERIFY_STRUCTURE / PIN_MODIFY_STRUCTURE into the abData of PC_to_RDR_Secure (CCID 6.1.11): bPINOperation, then the
  // structure without bTimerOut2 and ulDataLength (and, for a modification, without the message indexes bNumberMessage leaves out).
  const uint32_t fixed = modify ? 24 : 19;   // up to and including ulDataLength
  if (structure.size() < fixed) [[unlikely]] return scard::kInvalidParameter;
  const uint32_t data_length = get_le32(structure, fixed - 4);
  if (structure.size() != fixed + data_length || data_length < 4) [[unlikely]] return scard::kInvalidParameter;
  ByteBuffer message(device_.allocator_);
  bool ok = message.put8(operation) && message.put8(structure[0]);
  if (!modify) {
    ok = ok && message.append(structure.subview(2, 13));                   // bmFormatString .. bTeoPrologue
  } else {
    const uint8_t messages = structure[11];
    ok = ok && message.append(structure.subview(2, 13));                   // bmFormatString .. bMsgIndex1
    if (messages >= 2) ok = ok && message.put8(structure[15]);
    if (messages >= 3) ok = ok && message.put8(structure[16]);
    ok = ok && message.append(structure.subview(17, 3));                   // bTeoPrologue
  }
  ok = ok && message.append(structure.subview(fixed, data_length));
  if (!ok) [[unlikely]] return scard::kNoMemory;
  const bool t1_tpdu = device_.descriptor().level() == ccid_feature::kTpdu && parameters_.protocol == kProtocolT1;
  if (t1_tpdu) {
    // The reader builds the I-block around the PIN APDU from this prologue (NAD, PCB, LEN).
    const uint64_t prologue = message.size() - data_length - 3;
    ByteView bytes = message.writable_view();
    bytes[prologue] = 0;
    bytes[prologue + 1] = static_cast<uint8_t>(t1_.send_sequence() << 6);
    bytes[prologue + 2] = 0;
  }
  CcidReply reply;
  ByteBuffer data(device_.allocator_);
  const uint32_t status = device_.command(ccid_message::kSecure, slot_, 0, 0, 0, message.view(), &reply, &data);
  if (status != scard::kSuccess) [[unlikely]] return status;
  if (reply.command_status() != 0) {
    if (reply.error == ccid_error::kPinTimeout) return scard::kTimeout;
    if (reply.error == ccid_error::kPinCancelled) return scard::kCancelledByUser;
    return scard::kCommError;
  }
  ConstByteView answer = data.view();
  if (t1_tpdu) {
    // The card's I-block: its INF is the response.
    const uint32_t edc = t1_.crc() ? 2 : 1;
    if (answer.size() < 3 + edc || answer[2] + 3u + edc != answer.size() || (answer[1] & 0x80)) [[unlikely]] return scard::kCommError;
    answer = answer.subview(3, answer[2]);
    t1_.exchanged_by_reader();
  }
  if (!out->append(answer)) [[unlikely]] return scard::kNoMemory;
  return scard::kSuccess;
}

uint32_t CcidSlot::control(uint32_t code, ConstByteView in, ByteBuffer* out) {
  const CcidDescriptor& d = device_.descriptor();
  if (code == ioctl::kGetFeatureRequest) {
    // TLV: tag, length 4, the control code big-endian.
    auto feature = [&](uint8_t tag, uint32_t value) {
      return out->put8(tag) && out->put8(4) && out->put8(static_cast<uint8_t>(value >> 24)) && out->put8(static_cast<uint8_t>(value >> 16)) &&
             out->put8(static_cast<uint8_t>(value >> 8)) && out->put8(static_cast<uint8_t>(value));
    };
    bool ok = true;
    if (d.pin_support & 1) ok = ok && feature(ioctl::kFeatureVerifyPinDirect, ioctl::kVerifyPinDirect);
    if (d.pin_support & 2) ok = ok && feature(ioctl::kFeatureModifyPinDirect, ioctl::kModifyPinDirect);
    if (d.pin_support & 3) ok = ok && feature(ioctl::kFeatureIfdPinProperties, ioctl::kIfdPinProperties);
    ok = ok && feature(ioctl::kFeatureCcidEscCommand, ioctl::kCcidEscape);
    return ok ? scard::kSuccess : scard::kNoMemory;
  }
  if (code == ioctl::kCcidEscape) {
    CcidReply reply;
    const uint32_t status = device_.command(ccid_message::kEscape, slot_, 0, 0, 0, in, &reply, out);
    if (status != scard::kSuccess) [[unlikely]] return status;
    if (reply.command_status() != 0) return reply.error == ccid_error::kCmdNotSupported ? scard::kUnsupportedFeature : scard::kCommError;
    return scard::kSuccess;
  }
  if (code == ioctl::kVerifyPinDirect && (d.pin_support & 1)) {
    if (!active_) [[unlikely]] return scard::kNotReady;
    return secure(0, in, false, out);
  }
  if (code == ioctl::kModifyPinDirect && (d.pin_support & 2)) {
    if (!active_) [[unlikely]] return scard::kNotReady;
    return secure(1, in, true, out);
  }
  if (code == ioctl::kIfdPinProperties && (d.pin_support & 3)) {
    // PIN_PROPERTIES_STRUCTURE: wLcdLayout, bEntryValidationCondition (the validation key), bTimeOut2.
    const bool ok = out->put8(static_cast<uint8_t>(d.lcd_layout)) && out->put8(static_cast<uint8_t>(d.lcd_layout >> 8)) && out->put8(0x02) && out->put8(0);
    return ok ? scard::kSuccess : scard::kNoMemory;
  }
  return scard::kErrorInvalidFunction;
}

}  // namespace smartcard
