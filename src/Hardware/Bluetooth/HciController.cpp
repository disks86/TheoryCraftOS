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

#include "Hardware/Bluetooth/HciController.hpp"
#include "Kernel/Delay.hpp"

namespace hardware {

using namespace hci;

namespace {
constexpr uint8_t kPbStart = 0x02, kPbContinue = 0x01;
constexpr uint32_t kMaxDrain = 64;

void copy_text(char* out, uint32_t capacity, ConstByteView text) {
  uint32_t n = 0;
  for (; n < text.size() && n + 1 < capacity && text[n] != 0; ++n) out[n] = static_cast<char>(text[n]);
  out[n] = 0;
}
}

// ------------------------------------------------------------------ commands

HciResult HciController::command(uint16_t opcode, ConstByteView params, uint32_t timeout_ms) {
  if (!transport_.present()) [[unlikely]] return HciResult::Transport;
  uint8_t packet[3 + kMaxCommandParams];
  ByteWriter out{ByteView(packet)};
  if (!build_command(opcode, params, out)) return HciResult::NoRoom;
  waiting_ = true;
  answered_ = false;
  waiting_opcode_ = opcode;
  answer_ = HciResult::Timeout;
  reply_size_ = 0;
  status_ = 0;
  if (!transport_.send_command(out.written())) [[unlikely]] {
    waiting_ = false;
    return HciResult::Transport;
  }
  const uint64_t limit = uint64_t{timeout_ms} * 10;                  // (100 microseconds a round)
  for (uint64_t round = 0; round < limit && !answered_; ++round) {
    uint16_t length = 0;
    uint8_t event_bytes[2 + kMaxEventParams];
    if (transport_.poll_event(ByteView(event_bytes), &length)) {
      Event event;
      if (parse_event(ConstByteView(event_bytes, length), &event)) {
        ++events_seen_;
        handle_event(event);
      } else {
        ++malformed_;
      }
      continue;
    }
    if (!transport_.present()) [[unlikely]] { waiting_ = false; return HciResult::Transport; }
    delay_us(100);
  }
  waiting_ = false;
  return answered_ ? answer_ : HciResult::Timeout;
}

// ------------------------------------------------------------------ running

// Events only (no ACL data): what a wait inside a handler may do without a second packet being handled under the first.
uint32_t HciController::drain_events() {
  uint32_t count = 0;
  for (uint32_t i = 0; i < kMaxDrain; ++i) {
    uint8_t buffer[2 + kMaxEventParams];
    uint16_t length = 0;
    if (!transport_.poll_event(ByteView(buffer), &length)) break;
    Event event;
    ++count;
    if (parse_event(ConstByteView(buffer, length), &event)) {
      ++events_seen_;
      handle_event(event);
    } else {
      ++malformed_;
    }
  }
  return count;
}

uint32_t HciController::poll() {
  uint32_t count = drain_events();
  for (uint32_t i = 0; i < kMaxDrain; ++i) {
    count += drain_events();                                       // (events first, every time: data sent after an event (the keys after the encryption change) must find its effect in place)
    uint8_t buffer[4 + kMaxAclData + 8];
    uint16_t length = 0;
    if (!transport_.poll_acl(ByteView(buffer), &length)) break;
    ++count;
    AclPacket packet;
    if (!parse_acl(ConstByteView(buffer, length), &packet)) { ++malformed_; continue; }
    ++acl_received_;
    const HciLink* l = link(packet.handle);
    if (l && acl_handler_) acl_handler_(acl_context_, *l, packet.boundary, packet.data);
  }
  ++ticks_;
  process_incoming();
  return count;
}

bool HciController::wait_for(bool (*done)(void*), void* context, uint32_t timeout_ms) {
  const uint64_t limit = uint64_t{timeout_ms} * 10;
  for (uint64_t round = 0; round < limit; ++round) {
    if (done(context)) return true;
    if (poll() == 0) delay_us(100);
  }
  return done(context);
}

void HciController::process_incoming() {
  if (waiting_) return;
  for (KeyRequest& request : key_requests_) {
    if (!request.used) continue;
    request.used = false;
    uint8_t ltk[16] = {};
    uint8_t params[18];
    ByteWriter out{ByteView(params)};
    out.le16(request.handle);
    if (key_handler_ && key_handler_(key_context_, request.handle, request.random, request.ediv, ltk)) {
      out.bytes(ConstByteView(ltk, 16));
      command(kOpLeLongTermKeyReply, out.written(), 1000);
    } else {
      command(kOpLeLongTermKeyNegativeReply, out.written(), 1000);
    }
  }
  for (Incoming& request : incoming_) {
    if (!request.used) continue;
    request.used = false;
    uint8_t params[7];
    ByteWriter out{ByteView(params)};
    out.bytes(ConstByteView(request.address.b, 6));
    const bool acl = request.link_type == 1;
    if (acl && incoming_filter_ && incoming_filter_(incoming_context_, request.address, request.class_of_device)) {
      out.u8(0);                                                   // become the central of the link (a role switch): the host keeps the piconet
      for (uint32_t i = 0; i < 4; ++i) {
        if (accepted_used_[i] && accepted_[i] != request.address) continue;
        accepted_used_[i] = true;
        accepted_[i] = request.address;
        break;
      }
      command(kOpAcceptConnection, out.written(), 1000);
    } else if (acl && accept_incoming_) {
      out.u8(1);                                                   // stay the peripheral of the link
      command(kOpAcceptConnection, out.written(), 1000);
    } else {
      out.u8(0x0F);                                                // rejected: unacceptable address
      ++incoming_refused_;
      command(kOpRejectConnection, out.written(), 1000);
    }
  }
}

// ------------------------------------------------------------------ events

void HciController::handle_event(const Event& event) {
  if (hook_ && hook_(hook_context_, event)) return;
  switch (event.code) {
    case kEvCommandComplete: {
      CommandComplete c;
      if (!parse_command_complete(event, &c)) { ++malformed_; return; }
      if (waiting_ && c.opcode == waiting_opcode_) {
        const uint32_t n = c.returned.size() < sizeof reply_ ? static_cast<uint32_t>(c.returned.size()) : sizeof reply_;
        for (uint32_t i = 0; i < n; ++i) reply_[i] = c.returned[i];
        reply_size_ = n;
        status_ = n ? reply_[0] : 0;
        answer_ = status_ == 0 ? HciResult::Ok : HciResult::Status;
        answered_ = true;
      }
      break;
    }
    case kEvCommandStatus: {
      CommandStatus s;
      if (!parse_command_status(event, &s)) { ++malformed_; return; }
      if (waiting_ && s.opcode == waiting_opcode_) {
        status_ = s.status;
        reply_size_ = 0;
        answer_ = s.status == 0 ? HciResult::Ok : HciResult::Status;
        answered_ = true;
      }
      break;
    }
    case kEvInquiryComplete:
      inquiring_ = false;
      break;
    case kEvInquiryResult:
    case kEvInquiryResultWithRssi:
    case kEvExtendedInquiryResult: {
      InquiryResult results[16];
      const int n = parse_inquiry_results(event, ArrayView<InquiryResult>(results));
      if (n < 0) { ++malformed_; return; }
      for (int i = 0; i < n; ++i) note_device(results[i].address, false, 0, results[i].class_of_device, results[i].rssi, results[i].eir, 0);
      break;
    }
    case kEvRemoteNameRequestComplete: {
      ByteReader in(event.params);
      const uint8_t status = in.u8();
      BdAddr address;
      in.read_into(ByteView(address.b, 6));
      const ConstByteView name = in.take(in.remaining());
      if (!in.ok()) { ++malformed_; return; }
      for (uint32_t i = 0; i < device_count_; ++i)
        if (status == 0 && !devices_[i].le && devices_[i].address == address) copy_text(devices_[i].name, sizeof devices_[i].name, name);
      break;
    }
    case kEvConnectionComplete: {
      ConnectionComplete c;
      if (!parse_connection_complete(event, &c)) { ++malformed_; return; }
      bool incoming = false;
      for (uint32_t i = 0; i < 4; ++i)
        if (accepted_used_[i] && accepted_[i] == c.address) { accepted_used_[i] = false; incoming = true; }
      if (c.status == 0) {
        if (HciLink* l = add_link(c.handle, c.address, false, 0, true)) l->incoming = incoming;
      } else {
        HciSecurityEvent e;
        e.kind = HciSecurityKind::ConnectionFailed;
        e.address = c.address;
        e.status = c.status;
        queue_security(e);
      }
      break;
    }
    case kEvConnectionRequest: {
      ConnectionRequest r;
      if (!parse_connection_request(event, &r)) { ++malformed_; return; }
      if (r.link_type == 1) note_device(r.address, false, 0, r.class_of_device, 127, ConstByteView(), 0);     // (a device that connects is listed, bonded or not)
      for (Incoming& slot : incoming_)
        if (!slot.used) { slot.used = true; slot.address = r.address; slot.class_of_device = r.class_of_device; slot.link_type = r.link_type; break; }
      break;
    }
    case kEvLinkKeyRequest:
    case kEvPinCodeRequest:
    case kEvIoCapabilityRequest:
    case kEvUserPasskeyRequest: {
      ByteReader in(event.params);
      HciSecurityEvent e;
      in.read_into(ByteView(e.address.b, 6));
      if (!in.ok()) { ++malformed_; return; }
      e.kind = event.code == kEvLinkKeyRequest ? HciSecurityKind::LinkKeyRequest : event.code == kEvPinCodeRequest ? HciSecurityKind::PinCodeRequest
             : event.code == kEvIoCapabilityRequest ? HciSecurityKind::IoCapabilityRequest : HciSecurityKind::UserPasskeyRequest;
      queue_security(e);
      break;
    }
    case kEvLinkKeyNotification: {
      ByteReader in(event.params);
      HciSecurityEvent e;
      e.kind = HciSecurityKind::LinkKeyNotification;
      in.read_into(ByteView(e.address.b, 6));
      in.read_into(ByteView(e.key));
      e.key_type = in.u8();
      if (!in.ok()) { ++malformed_; return; }
      queue_security(e);
      break;
    }
    case kEvIoCapabilityResponse: {
      ByteReader in(event.params);
      HciSecurityEvent e;
      e.kind = HciSecurityKind::IoCapabilityResponse;
      in.read_into(ByteView(e.address.b, 6));
      e.io_capability = in.u8();
      in.skip(1);                                                  // (out of band data present)
      e.authentication = in.u8();
      if (!in.ok()) { ++malformed_; return; }
      queue_security(e);
      break;
    }
    case kEvUserConfirmationRequest:
    case kEvUserPasskeyNotification: {
      ByteReader in(event.params);
      HciSecurityEvent e;
      e.kind = event.code == kEvUserConfirmationRequest ? HciSecurityKind::UserConfirmationRequest : HciSecurityKind::UserPasskeyNotification;
      in.read_into(ByteView(e.address.b, 6));
      e.value = in.le32();
      if (!in.ok()) { ++malformed_; return; }
      queue_security(e);
      break;
    }
    case kEvSimplePairingComplete: {
      ByteReader in(event.params);
      HciSecurityEvent e;
      e.kind = HciSecurityKind::SimplePairingComplete;
      e.status = in.u8();
      in.read_into(ByteView(e.address.b, 6));
      if (!in.ok()) { ++malformed_; return; }
      queue_security(e);
      break;
    }
    case kEvAuthenticationComplete: {
      ByteReader in(event.params);
      HciSecurityEvent e;
      e.kind = HciSecurityKind::AuthenticationComplete;
      e.status = in.u8();
      e.handle = in.le16() & 0x0FFF;
      if (!in.ok()) { ++malformed_; return; }
      if (const HciLink* l = link(e.handle)) e.address = l->address;
      queue_security(e);
      break;
    }
    case kEvDisconnectionComplete: {
      DisconnectionComplete d;
      if (!parse_disconnection_complete(event, &d)) { ++malformed_; return; }
      if (d.status == 0) remove_link(d.handle);
      break;
    }
    case kEvNumberOfCompletedPackets: {
      ByteReader in(event.params);
      const uint8_t count = in.u8();
      uint16_t handles[16], counts[16];
      if (!in.ok() || count > 16 || in.remaining() < uint64_t{count} * 4) { ++malformed_; return; }
      for (uint32_t i = 0; i < count; ++i) handles[i] = in.le16() & 0x0FFF;
      for (uint32_t i = 0; i < count; ++i) counts[i] = in.le16();
      for (uint32_t i = 0; i < count; ++i) give_credits(handles[i], counts[i]);
      break;
    }
    case kEvEncryptionChange: {
      ByteReader in(event.params);
      const uint8_t status = in.u8();
      const uint16_t handle = in.le16() & 0x0FFF;
      const uint8_t enabled = in.u8();
      if (!in.ok()) { ++malformed_; return; }
      for (HciLink& l : links_)
        if (l.used && l.handle == handle) l.encrypted = status == 0 && enabled != 0;
      if (encryption_handler_) encryption_handler_(encryption_context_, handle, status, status == 0 && enabled != 0);
      break;
    }
    case kEvHardwareError:
      ++hardware_errors_;
      break;
    case kEvLeMeta:
      handle_le_meta(event);
      break;
    default:
      break;
  }
}

void HciController::handle_le_meta(const Event& event) {
  if (event.params.empty()) { ++malformed_; return; }
  switch (event.params[0]) {
    case kLeAdvertisingReport: {
      AdvertisingReport reports[8];
      const int n = parse_advertising_reports(event, ArrayView<AdvertisingReport>(reports));
      if (n < 0) { ++malformed_; return; }
      for (int i = 0; i < n; ++i) note_device(reports[i].address, true, reports[i].address_type, 0, reports[i].rssi, reports[i].data, reports[i].event_type);
      break;
    }
    case kLeLongTermKeyRequest: {
      ByteReader in(event.params);
      in.skip(1);
      KeyRequest request;
      request.handle = in.le16() & 0x0FFF;
      in.read_into(ByteView(request.random));
      request.ediv = in.le16();
      if (!in.ok()) { ++malformed_; return; }
      request.used = true;
      for (KeyRequest& slot : key_requests_)
        if (!slot.used) { slot = request; break; }
      break;
    }
    case kLeConnectionComplete:
    case kLeEnhancedConnectionComplete: {
      LeConnectionComplete c;
      if (!parse_le_connection_complete(event, &c)) { ++malformed_; return; }
      if (c.status == 0) add_link(c.handle, c.peer, true, c.peer_address_type, c.role == 0);
      break;
    }
    default:
      break;
  }
}

void HciController::note_device(const BdAddr& address, bool le, uint8_t address_type, uint32_t class_of_device, int8_t rssi, ConstByteView data, uint8_t advertising_type) {
  HciDevice* d = nullptr;
  for (uint32_t i = 0; i < device_count_ && !d; ++i)
    if (devices_[i].le == le && devices_[i].address == address && (!le || devices_[i].address_type == address_type)) d = &devices_[i];
  if (!d) {
    if (device_count_ == kMaxDevices) return;                    // (the table is full: the strongest are not chosen, the first stay)
    d = &devices_[device_count_++];
    *d = HciDevice();
    d->address = address;
    d->le = le;
    d->address_type = address_type;
  }
  d->last_seen = ticks_;
  if (rssi != 127) d->rssi = rssi;
  if (class_of_device) d->class_of_device = class_of_device;
  ConstByteView name = find_ad_structure(data, kAdName);
  if (name.empty()) name = find_ad_structure(data, kAdShortName);
  if (!name.empty()) copy_text(d->name, sizeof d->name, name);
  const ConstByteView appearance = find_ad_structure(data, kAdAppearance);
  if (appearance.size() >= 2) d->appearance = static_cast<uint16_t>(appearance[0] | (appearance[1] << 8));
  if (le && advertising_type == 0) d->connectable = true;
}

// ------------------------------------------------------------------ links

HciLink* HciController::add_link(uint16_t handle, const BdAddr& address, bool le, uint8_t address_type, bool central) {
  HciLink* slot = nullptr;
  for (HciLink& l : links_) {
    if (l.used && l.handle == handle) { slot = &l; break; }
    if (!l.used && !slot) slot = &l;
  }
  if (!slot) return nullptr;
  slot->used = true;
  slot->handle = handle;
  slot->address = address;
  slot->le = le;
  slot->address_type = address_type;
  slot->central = central;
  slot->encrypted = false;
  slot->incoming = false;
  if (link_handler_) link_handler_(link_context_, *slot, true);
  return slot;
}

void HciController::remove_link(uint16_t handle) {
  for (HciLink& l : links_) {
    if (!l.used || l.handle != handle) continue;
    if (link_handler_) link_handler_(link_context_, l, false);
    l.used = false;
  }
}

const HciLink* HciController::link(uint16_t handle) const {
  for (const HciLink& l : links_)
    if (l.used && l.handle == handle) return &l;
  return nullptr;
}

const HciLink* HciController::find_link(const BdAddr& address) const {
  for (const HciLink& l : links_)
    if (l.used && l.address == address) return &l;
  return nullptr;
}

uint32_t HciController::link_count() const {
  uint32_t n = 0;
  for (const HciLink& l : links_) n += l.used;
  return n;
}

uint16_t* HciController::credits_for(const HciLink& l) { return l.le && info_.le_packets != 0 ? &le_credits_ : &acl_credits_; }

void HciController::give_credits(uint16_t handle, uint16_t count) {
  const HciLink* l = link(handle);
  if (!l) return;
  uint16_t* credits = credits_for(*l);
  const uint16_t limit = l->le && info_.le_packets != 0 ? info_.le_packets : info_.acl_packets;
  *credits = static_cast<uint16_t>(count > limit - *credits ? limit : *credits + count);       // (never more than the controller has)
}

HciResult HciController::connect(const BdAddr& address) {
  uint8_t params[13];
  ByteWriter out{ByteView(params)};
  out.bytes(ConstByteView(address.b, 6));
  out.le16(0xCC18);                                  // DM1 DH1 DM3 DH3 DM5 DH5
  out.u8(2);                                         // page scan repetition mode R2
  out.u8(0);
  out.le16(0);
  out.u8(1);                                         // a role switch is fine
  return command(kOpCreateConnection, out.written());
}

HciResult HciController::connect_le(const BdAddr& address, uint8_t address_type) {
  uint8_t params[25];
  ByteWriter out{ByteView(params)};
  out.le16(0x0060);                                  // scan interval (60 ms) and window (30 ms)
  out.le16(0x0030);
  out.u8(0);                                         // no accept list: connect to this address
  out.u8(address_type);
  out.bytes(ConstByteView(address.b, 6));
  out.u8(0);                                         // our address is the public one
  out.le16(0x0018);                                  // connection interval 30 to 50 ms
  out.le16(0x0028);
  out.le16(0);                                       // latency
  out.le16(0x00C8);                                  // supervision timeout 2 s
  out.le16(0);
  out.le16(0);
  return command(kOpLeCreateConnection, out.written());
}

HciResult HciController::start_encryption(uint16_t handle, const uint8_t random[8], uint16_t ediv, const uint8_t ltk[16]) {
  uint8_t params[28];
  ByteWriter out{ByteView(params)};
  out.le16(handle);
  out.bytes(ConstByteView(random, 8));
  out.le16(ediv);
  out.bytes(ConstByteView(ltk, 16));
  return command(kOpLeStartEncryption, out.written());
}

HciResult HciController::set_connection_encryption(uint16_t handle, bool on) {
  const uint8_t params[3] = {static_cast<uint8_t>(handle), static_cast<uint8_t>(handle >> 8), static_cast<uint8_t>(on ? 1 : 0)};
  return command(kOpSetConnectionEncryption, ConstByteView(params, 3));
}

HciResult HciController::disconnect(uint16_t handle, uint8_t reason) {
  uint8_t params[3] = {static_cast<uint8_t>(handle), static_cast<uint8_t>(handle >> 8), reason};
  return command(kOpDisconnect, ConstByteView(params, 3));
}

HciResult HciController::send_acl(uint16_t handle, ConstByteView data, uint32_t timeout_ms) {
  const HciLink* l = link(handle);
  if (!l || data.empty()) [[unlikely]] return HciResult::Malformed;
  const bool own_buffers = l->le && info_.le_packets != 0;
  const uint32_t mtu = own_buffers ? info_.le_mtu : info_.acl_mtu;
  if (mtu == 0) return HciResult::NoRoom;
  uint16_t* credits = credits_for(*l);
  uint64_t sent = 0;
  while (sent < data.size()) {
    const uint64_t rest = data.size() - sent;
    const uint32_t chunk = static_cast<uint32_t>(rest < mtu ? rest : mtu);
    const uint64_t limit = uint64_t{timeout_ms} * 10;
    uint64_t round = 0;
    while (*credits == 0 && round < limit) {                       // (the controller has no free buffer: wait for it to say so)
      if (drain_events() == 0) delay_us(100);
      ++round;
      if (!link(handle)) [[unlikely]] return HciResult::Transport;
    }
    if (*credits == 0) return HciResult::Timeout;
    uint8_t packet[4 + kMaxAclData];
    ByteWriter out{ByteView(packet)};
    if (!build_acl(handle, sent == 0 ? kPbStart : kPbContinue, data.subview(sent, chunk), out)) return HciResult::NoRoom;
    --*credits;
    if (!transport_.send_acl(out.written())) [[unlikely]] return HciResult::Transport;
    sent += chunk;
  }
  return HciResult::Ok;
}

// ------------------------------------------------------------------ classic security

void HciController::queue_security(const HciSecurityEvent& event) {
  if (security_count_ == kMaxSecurityEvents) {                     // (full: the oldest goes; its question times out in the controller)
    security_head_ = (security_head_ + 1) % kMaxSecurityEvents;
    --security_count_;
    ++security_dropped_;
  }
  security_[(security_head_ + security_count_) % kMaxSecurityEvents] = event;
  ++security_count_;
}

bool HciController::take_security_event(HciSecurityEvent* out) {
  if (security_count_ == 0) return false;
  *out = security_[security_head_];
  security_head_ = (security_head_ + 1) % kMaxSecurityEvents;
  --security_count_;
  return true;
}

HciResult HciController::address_command(uint16_t opcode, const BdAddr& address, ConstByteView more) {
  uint8_t params[6 + 32];
  if (more.size() > 32) return HciResult::NoRoom;
  ByteWriter out{ByteView(params)};
  out.bytes(ConstByteView(address.b, 6));
  out.bytes(more);
  return command(opcode, out.written());
}

HciResult HciController::authenticate(uint16_t handle) {
  const uint8_t params[2] = {static_cast<uint8_t>(handle), static_cast<uint8_t>(handle >> 8)};
  return command(kOpAuthenticationRequested, ConstByteView(params, 2));
}

HciResult HciController::link_key_reply(const BdAddr& address, const uint8_t key[16]) { return address_command(kOpLinkKeyReply, address, ConstByteView(key, 16)); }
HciResult HciController::link_key_negative_reply(const BdAddr& address) { return address_command(kOpLinkKeyNegativeReply, address); }
HciResult HciController::pin_code_negative_reply(const BdAddr& address) { return address_command(kOpPinCodeNegativeReply, address); }
HciResult HciController::user_passkey_negative_reply(const BdAddr& address) { return address_command(kOpUserPasskeyNegativeReply, address); }

HciResult HciController::pin_code_reply(const BdAddr& address, ConstByteView pin) {
  if (pin.empty() || pin.size() > 16) [[unlikely]] return HciResult::Malformed;
  uint8_t more[17] = {};
  more[0] = static_cast<uint8_t>(pin.size());
  ByteView(more).subview(1, pin.size()).copy_from(pin);
  return address_command(kOpPinCodeReply, address, ConstByteView(more, 17));
}

HciResult HciController::io_capability_reply(const BdAddr& address, uint8_t io_capability, uint8_t authentication) {
  const uint8_t more[3] = {io_capability, 0, authentication};      // (no out of band data)
  return address_command(kOpIoCapabilityReply, address, ConstByteView(more, 3));
}

HciResult HciController::io_capability_negative_reply(const BdAddr& address, uint8_t reason) { return address_command(kOpIoCapabilityNegativeReply, address, ConstByteView(&reason, 1)); }

HciResult HciController::user_confirmation_reply(const BdAddr& address, bool accept) {
  return address_command(accept ? kOpUserConfirmationReply : kOpUserConfirmationNegativeReply, address);
}

HciResult HciController::user_passkey_reply(const BdAddr& address, uint32_t passkey) {
  const uint8_t more[4] = {static_cast<uint8_t>(passkey), static_cast<uint8_t>(passkey >> 8), static_cast<uint8_t>(passkey >> 16), static_cast<uint8_t>(passkey >> 24)};
  return address_command(kOpUserPasskeyReply, address, ConstByteView(more, 4));
}

HciResult HciController::write_scan_enable(uint8_t mode) {
  const HciResult r = command(kOpWriteScanEnable, ConstByteView(&mode, 1));
  if (r == HciResult::Ok) scan_enable_ = mode;
  return r;
}

// ------------------------------------------------------------------ finding

const HciDevice* HciController::find_device(const BdAddr& address) const {
  for (uint32_t i = 0; i < device_count_; ++i)
    if (devices_[i].address == address) return &devices_[i];
  return nullptr;
}

HciResult HciController::start_inquiry(uint8_t length) {
  if (inquiring_) return HciResult::Ok;
  const uint8_t params[5] = {0x33, 0x8B, 0x9E, length, 0};         // the general inquiry access code, no limit on the answers
  const HciResult r = command(kOpInquiry, ConstByteView(params, 5));
  inquiring_ = r == HciResult::Ok;
  return r;
}

HciResult HciController::cancel_inquiry() {
  const HciResult r = command(kOpInquiryCancel);
  if (r == HciResult::Ok) inquiring_ = false;
  return r;
}

HciResult HciController::start_le_scan(bool active) {
  if (le_scanning_) return HciResult::Ok;
  if (!info_.le_supported) return HciResult::Status;
  uint8_t params[7];
  ByteWriter out{ByteView(params)};
  out.u8(active ? 1 : 0);
  out.le16(0x0060);
  out.le16(0x0030);
  out.u8(0);                                                       // public address, accept every advertiser
  out.u8(0);
  HciResult r = command(kOpLeSetScanParameters, out.written());
  if (r != HciResult::Ok) [[unlikely]] return r;
  const uint8_t enable[2] = {1, 0};
  r = command(kOpLeSetScanEnable, ConstByteView(enable, 2));
  le_scanning_ = r == HciResult::Ok;
  return r;
}

HciResult HciController::stop_le_scan() {
  const uint8_t enable[2] = {0, 0};
  const HciResult r = command(kOpLeSetScanEnable, ConstByteView(enable, 2));
  if (r == HciResult::Ok) le_scanning_ = false;
  return r;
}

HciResult HciController::request_name(const BdAddr& address) {
  uint8_t params[10];
  ByteWriter out{ByteView(params)};
  out.bytes(ConstByteView(address.b, 6));
  out.u8(2);
  out.u8(0);
  out.le16(0);
  return command(kOpRemoteNameRequest, out.written());
}

// ------------------------------------------------------------------ bring-up

HciResult HciController::initialize() {
  initialized_ = false;
  info_ = HciInfo();
  device_count_ = 0;
  for (HciLink& l : links_) l.used = false;
  HciResult r = command(kOpReset, ConstByteView(), 5000);
  if (r != HciResult::Ok) [[unlikely]] return r;
  inquiring_ = le_scanning_ = false;
  r = command(kOpReadLocalVersion);
  if (r != HciResult::Ok) [[unlikely]] return r;
  {
    ByteReader in(reply());
    in.skip(1);
    info_.hci_version = in.u8();
    info_.hci_revision = in.le16();
    info_.lmp_version = in.u8();
    info_.manufacturer = in.le16();
    info_.lmp_subversion = in.le16();
    if (!in.ok()) [[unlikely]] return HciResult::Malformed;
  }
  r = command(kOpReadBdAddr);
  if (r != HciResult::Ok) [[unlikely]] return r;
  {
    ByteReader in(reply());
    in.skip(1);
    in.read_into(ByteView(info_.address.b, 6));
    if (!in.ok()) [[unlikely]] return HciResult::Malformed;
  }
  r = command(kOpReadBufferSize);
  if (r != HciResult::Ok) [[unlikely]] return r;
  {
    ByteReader in(reply());
    in.skip(1);
    info_.acl_mtu = in.le16();
    info_.sco_mtu = in.u8();
    info_.acl_packets = in.le16();
    info_.sco_packets = in.le16();
    if (!in.ok() || info_.acl_mtu == 0 || info_.acl_packets == 0) [[unlikely]] return HciResult::Malformed;
  }
  r = command(kOpReadLocalFeatures);
  if (r == HciResult::Ok) {
    ByteReader in(reply());
    in.skip(1);
    in.read_into(ByteView(info_.features));
  }
  info_.le_supported = (info_.features[4] & 0x40) != 0;
  info_.simple_pairing = (info_.features[6] & 0x08) != 0;
  const uint8_t event_mask[8] = {0xFF, 0xFF, 0xFB, 0xFF, 0x07, 0xF8, 0xBF, 0x3D};
  command(kOpSetEventMask, ConstByteView(event_mask, 8));
  const uint8_t extended = 2;
  command(kOpWriteInquiryMode, ConstByteView(&extended, 1));      // (inquiry results with the signal strength and the name when the controller can)
  if (info_.simple_pairing) {
    const uint8_t on = 1;
    command(kOpWriteSimplePairingMode, ConstByteView(&on, 1));
  }
  if (info_.le_supported) {
    r = command(kOpLeReadBufferSize);
    if (r == HciResult::Ok) {
      ByteReader in(reply());
      in.skip(1);
      info_.le_mtu = in.le16();
      info_.le_packets = in.u8();
    }
    r = command(kOpLeReadLocalFeatures);
    if (r == HciResult::Ok) {
      ByteReader in(reply());
      in.skip(1);
      in.read_into(ByteView(info_.le_features));
    }
    const uint8_t host[2] = {1, 0};
    command(kOpWriteLeHostSupported, ConstByteView(host, 2));
    const uint8_t le_mask[8] = {0x1F, 0, 0, 0, 0, 0, 0, 0};          // connection complete, advertising reports, update complete, remote features, long term key request
    command(kOpLeSetEventMask, ConstByteView(le_mask, 8));
  }
  if (info_.classic_supported) {
    const uint8_t policy[2] = {0x01, 0x00};                        // role switches allowed (an incoming link is taken as its central)
    command(kOpWriteDefaultLinkPolicy, ConstByteView(policy, 2));
  }
  const uint8_t not_discoverable = 0;
  command(kOpWriteScanEnable, ConstByteView(&not_discoverable, 1)); // (the machine neither answers inquiries nor accepts connections until it is told to)
  scan_enable_ = 0;
  security_count_ = security_head_ = 0;
  for (bool& used : accepted_used_) used = false;
  acl_credits_ = info_.acl_packets;
  le_credits_ = info_.le_packets;
  initialized_ = true;
  return HciResult::Ok;
}

}  // namespace hardware
