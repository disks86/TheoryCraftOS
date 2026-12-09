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

#include "Network/Ssh/SshSecurityKey.hpp"
#include "Crypto/Crypto.hpp"

namespace network {

using filesystem::Status;

namespace {
// (Read and written whole, from any thread: an atomic pointer.)
ISecurityKeyDevice* g_security_key_device = nullptr;

// CTAPHID (CTAP 2.1 section 11.2). A message is one initialization packet (channel, command with the top bit set, length, 57 bytes)
// and continuation packets (channel, sequence number 0 to 127, 59 bytes).
constexpr uint32_t kReport = ISecurityKeyTransport::kReportSize, kInitData = kReport - 7, kContinuationData = kReport - 5;
constexpr uint32_t kMaxMessage = kInitData + 128 * kContinuationData;   // 7609 bytes
constexpr uint32_t kBroadcastChannel = 0xFFFFFFFFu;
constexpr uint32_t kCancelWaitMs = 500, kMaxStaleReports = 256;
constexpr uint8_t kCmdMsg = 0x03, kCmdInit = 0x06, kCmdCbor = 0x10, kCmdCancel = 0x11, kCmdKeepalive = 0x3B, kCmdError = 0x3F;
constexpr uint8_t kHidErrorChannelBusy = 0x06;
constexpr uint32_t kKeepaliveMs = 100;   // an authenticator at work says so every 100 ms
constexpr uint32_t kSliceMs = 250;       // how long one wait for a report is

// CTAP2 status codes (section 8.2) that say something else than "broken".
constexpr uint8_t kCtapOk = 0x00, kCtapInvalidCommand = 0x01, kCtapUnsupportedAlgorithm = 0x26, kCtapOperationDenied = 0x27, kCtapKeepaliveCancel = 0x2D,
                  kCtapNoCredentials = 0x2E, kCtapUserActionTimeout = 0x2F, kCtapPinInvalid = 0x31, kCtapPinBlocked = 0x32, kCtapPinAuthInvalid = 0x33,
                  kCtapPinAuthBlocked = 0x34, kCtapPinNotSet = 0x35, kCtapPuatRequired = 0x36, kCtapPinPolicyViolation = 0x37, kCtapUvBlocked = 0x3C,
                  kCtapUvInvalid = 0x3F;
constexpr uint8_t kCtapGetAssertion = 0x02;

void put_be32(ByteView out, uint32_t v) {
  out[0] = static_cast<uint8_t>(v >> 24);
  out[1] = static_cast<uint8_t>(v >> 16);
  out[2] = static_cast<uint8_t>(v >> 8);
  out[3] = static_cast<uint8_t>(v);
}
uint32_t get_be32(ConstByteView in) { return (uint32_t{in[0]} << 24) | (uint32_t{in[1]} << 16) | (uint32_t{in[2]} << 8) | in[3]; }

ConstByteView bytes_of(StringView text) { return ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()); }   // (characters are bytes)

// ---- CBOR (RFC 8949), as much as authenticatorGetAssertion needs: definite lengths only, which is all CTAP2 allows.

struct CborWriter {
  explicit CborWriter(ByteBuffer* o) : out(o) {}
  void head(uint8_t major, uint64_t value) {
    const uint8_t type = static_cast<uint8_t>(major << 5);
    if (value < 24) {
      ok = ok && out->put8(static_cast<uint8_t>(type | value));
    } else {
      const uint32_t bytes = value <= 0xFF ? 1 : value <= 0xFFFF ? 2 : value <= 0xFFFFFFFFull ? 4 : 8;
      ok = ok && out->put8(static_cast<uint8_t>(type | (bytes == 1 ? 24 : bytes == 2 ? 25 : bytes == 4 ? 26 : 27)));
      for (uint32_t i = bytes; i-- > 0;) ok = ok && out->put8(static_cast<uint8_t>(value >> (8 * i)));
    }
  }
  void unsigned_int(uint64_t v) { head(0, v); }
  void bytes(ConstByteView v) {
    head(2, v.size());
    ok = ok && out->append(v);
  }
  void text(StringView v) {
    head(3, v.size());
    ok = ok && out->append(bytes_of(v));
  }
  void array(uint64_t count) { head(4, count); }
  void map(uint64_t count) { head(5, count); }
  void boolean(bool v) { ok = ok && out->put8(v ? 0xF5 : 0xF4); }
  ByteBuffer* out;
  bool ok = true;
};

struct CborReader {
  explicit CborReader(ConstByteView in) : data(in) {}
  // The next item's major type and argument. (Indefinite lengths, which CTAP2 forbids, are an error.)
  bool head(uint8_t* major, uint64_t* value) {
    if (!ok || at >= data.size()) return fail();
    const uint8_t first = data[at++];
    *major = first >> 5;
    const uint8_t info = first & 0x1F;
    if (info < 24) {
      *value = info;
      return true;
    }
    if (info > 27) return fail();
    const uint32_t bytes = 1u << (info - 24);
    if (data.size() - at < bytes) return fail();
    *value = 0;
    for (uint32_t i = 0; i < bytes; ++i) *value = (*value << 8) | data[at++];
    return true;
  }
  bool take(uint64_t count, ConstByteView* out) {
    if (!ok || count > data.size() - at) return fail();
    *out = data.subview(at, count);
    at += count;
    return true;
  }
  // Steps over one item, whatever it is.
  bool skip(uint32_t depth = 0) {
    uint8_t major = 0;
    uint64_t value = 0;
    ConstByteView unused;
    if (depth > 8 || !head(&major, &value)) return fail();
    switch (major) {
      case 0:
      case 1:
      case 7:   // (simple values and floats: their bytes were the argument)
        return true;
      case 2:
      case 3:
        return take(value, &unused);
      case 4:
        for (uint64_t i = 0; i < value; ++i)
          if (!skip(depth + 1)) return false;
        return true;
      case 5:
        for (uint64_t i = 0; i < value; ++i)
          if (!skip(depth + 1) || !skip(depth + 1)) return false;
        return true;
      default:   // 6: a tag, then the item it tags
        return skip(depth + 1);
    }
  }
  bool fail() {
    ok = false;
    return false;
  }
  ConstByteView data;
  uint64_t at = 0;
  bool ok = true;
};

// An ECDSA signature as X9.62 writes it (SEQUENCE { INTEGER r, INTEGER s }) into r || s, 32 bytes each.
bool der_signature_to_raw(ConstByteView der, uint8_t out[64]) {
  if (der.size() < 8 || der[0] != 0x30 || der[1] != der.size() - 2 || der[1] >= 0x80) return false;
  uint64_t at = 2;
  for (uint32_t part = 0; part < 2; ++part) {
    if (der.size() - at < 2 || der[at] != 0x02) return false;
    uint64_t length = der[at + 1];
    at += 2;
    if (length == 0 || length > der.size() - at || (der[at] & 0x80)) return false;
    ConstByteView number = der.subview(at, length);
    at += length;
    while (number.size() > 1 && number[0] == 0) number = number.subview(1);
    if (number.size() > 32) return false;
    const ByteView to(out + 32 * part, 32);
    to.fill(0);
    to.subview(32 - number.size()).copy_from(number);
  }
  return at == der.size();
}

}  // namespace

void set_security_key_device(ISecurityKeyDevice* device) { __atomic_store_n(&g_security_key_device, device, __ATOMIC_RELEASE); }
ISecurityKeyDevice* security_key_device() { return __atomic_load_n(&g_security_key_device, __ATOMIC_ACQUIRE); }

CtapHidDevice::CtapHidDevice(allocators::IAllocator& allocator, ISecurityKeyTransport& transport, uint64_t nonce_seed)
    : allocator_(allocator), transport_(transport), nonce_seed_(nonce_seed) {}

Status CtapHidDevice::send_message(uint32_t channel, uint8_t command, ConstByteView payload) {
  if (payload.size() > kMaxMessage) [[unlikely]] return Status::InvalidArgument;
  uint8_t report[kReport];
  const ByteView packet(report, kReport);
  packet.fill(0);
  put_be32(packet, channel);
  packet[4] = static_cast<uint8_t>(command | 0x80);
  packet[5] = static_cast<uint8_t>(payload.size() >> 8);
  packet[6] = static_cast<uint8_t>(payload.size());
  uint64_t sent = payload.size() < kInitData ? payload.size() : kInitData;
  packet.subview(7, sent).copy_from(payload.first(sent));
  if (!transport_.send_report(packet)) [[unlikely]] return Status::NoMedia;
  for (uint8_t sequence = 0; sent < payload.size(); ++sequence) {
    const uint64_t take = payload.size() - sent < kContinuationData ? payload.size() - sent : kContinuationData;
    packet.fill(0);
    put_be32(packet, channel);
    packet[4] = sequence;
    packet.subview(5, take).copy_from(payload.subview(sent, take));
    if (!transport_.send_report(packet)) [[unlikely]] return Status::NoMedia;
    sent += take;
  }
  return Status::Ok;
}

// The answer to `command` on `channel`. The time is counted in what the transport waited and in the keepalives that came: the
// authenticator sends one every 100 ms while it works or waits for a touch.
Status CtapHidDevice::receive_message(uint32_t channel, uint8_t command, ByteBuffer* payload, uint32_t timeout_ms) {
  payload->clear();
  uint8_t report[kReport];
  const ByteView packet(report, kReport);
  uint64_t waited = 0, expected = 0;
  bool started = false;
  uint8_t sequence = 0;
  while (true) {
    if (waited >= timeout_ms) return Status::Busy;
    const uint32_t slice = timeout_ms - waited < kSliceMs ? static_cast<uint32_t>(timeout_ms - waited) : kSliceMs;
    const Status s = transport_.receive_report(packet, slice);
    if (s == Status::Busy) {
      waited += slice;
      continue;
    }
    if (s != Status::Ok) [[unlikely]] return s;
    if (get_be32(packet) != channel) continue;   // (another client's traffic)
    if (!started) {
      if (!(packet[4] & 0x80)) continue;   // (the tail of something that was given up on)
      const uint8_t got = packet[4] & 0x7F;
      const uint32_t length = (uint32_t{packet[5]} << 8) | packet[6];
      if (got == kCmdKeepalive) {
        waited += kKeepaliveMs;
        continue;
      }
      if (got == kCmdError) {
        // One byte says what was wrong; it is handed up as the message of an "error" answer.
        if (!payload->put8(length >= 1 ? packet[7] : 0)) [[unlikely]] return Status::OutOfMemory;
        return Status::InvalidArgument;
      }
      if (got != command || length > kMaxMessage) [[unlikely]] return Status::IoError;
      expected = length;
      const uint64_t take = expected < kInitData ? expected : kInitData;
      if (!payload->append(packet.subview(7, take))) [[unlikely]] return Status::OutOfMemory;
      started = true;
    } else {
      if (packet[4] != sequence) [[unlikely]] return Status::IoError;   // (an initialization packet, or a packet lost)
      ++sequence;
      const uint64_t left = expected - payload->size();
      const uint64_t take = left < kContinuationData ? left : kContinuationData;
      if (!payload->append(packet.subview(5, take))) [[unlikely]] return Status::OutOfMemory;
    }
    if (payload->size() == expected) return Status::Ok;
  }
}

void CtapHidDevice::cancel() {
  // No answer comes to a cancel itself: the pending request ends with a "cancelled" status. That answer is waited for (not for long) and
  // dropped, so that it is not taken for the answer to the next request.
  if (send_message(channel_, kCmdCancel, ConstByteView()) != Status::Ok) return;
  ByteBuffer dropped(allocator_);
  const Status ignored = receive_message(channel_, kCmdCbor, &dropped, reply_ms_ < kCancelWaitMs ? reply_ms_ : kCancelWaitMs);
  (void)ignored;
}

Status CtapHidDevice::open() {
  if (open_) return Status::Ok;
  // CTAPHID_INIT on the broadcast channel: the authenticator answers with our nonce and a channel of our own.
  uint8_t nonce[8];
  uint64_t state = nonce_seed_ * 0x9E3779B97F4A7C15ull + 0xD1B54A32D192ED03ull;
  for (uint8_t& b : nonce) {
    state ^= state >> 29;
    state *= 0xBF58476D1CE4E5B9ull;
    b = static_cast<uint8_t>(state >> 56);
  }
  nonce_seed_ = state;
  Status s = send_message(kBroadcastChannel, kCmdInit, ConstByteView(nonce, 8));
  if (s != Status::Ok) [[unlikely]] return s;
  ByteBuffer reply(allocator_);
  for (uint32_t tries = 0; tries < 8; ++tries) {
    s = receive_message(kBroadcastChannel, kCmdInit, &reply, reply_ms_);
    if (s == Status::Busy || s == Status::InvalidArgument) return Status::IoError;   // (no answer, or an error to the very first message)
    if (s != Status::Ok) [[unlikely]] return s;
    const ConstByteView r = reply.view();
    if (r.size() < 17) [[unlikely]] return Status::IoError;
    if (!crypto::equal_constant_time(r.data(), nonce, 8)) continue;   // (the answer to another client's request)
    channel_ = get_be32(r.subview(8, 4));
    protocol_version_ = r[12];
    capabilities_ = r[16];
    if (channel_ == kBroadcastChannel || channel_ == 0) [[unlikely]] return Status::IoError;
    open_ = true;
    return Status::Ok;
  }
  return Status::IoError;
}

// One request and its answer. InvalidArgument: the authenticator answered CTAPHID_ERROR (its code is the reply's one byte).
Status CtapHidDevice::exchange(uint8_t command, ConstByteView request, ByteBuffer* reply, uint32_t timeout_ms) {
  // What is still on its way from an exchange that was given up on (an answer that came too late, the rest of one that made no sense) is
  // not this request's answer.
  for (uint32_t i = 0; i < kMaxStaleReports; ++i) {
    uint8_t stale[kReport];
    const Status drained = transport_.receive_report(ByteView(stale, kReport), 0);
    if (drained == Status::Busy) break;
    if (drained != Status::Ok) [[unlikely]] return drained;
  }
  for (uint32_t tries = 0;; ++tries) {
    reply->clear();
    Status s = send_message(channel_, command, request);
    if (s != Status::Ok) [[unlikely]] return s;
    s = receive_message(channel_, command, reply, timeout_ms);
    // Busy with another client's request: wait a little (the transport's timed wait is the clock here) and ask again.
    if (s == Status::InvalidArgument && reply->size() == 1 && reply->view()[0] == kHidErrorChannelBusy && tries < 10) {
      uint8_t unused[kReport];
      const Status waited = transport_.receive_report(ByteView(unused, kReport), kKeepaliveMs);
      if (waited != Status::Ok && waited != Status::Busy) [[unlikely]] return waited;
      continue;
    }
    return s;
  }
}

Status CtapHidDevice::get_assertion(SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle, const uint8_t message_hash[32], uint8_t sk_flags,
                                    SecurityKeyAssertion* out) {
  *out = SecurityKeyAssertion();
  if (application.empty() || key_handle.empty()) [[unlikely]] return Status::InvalidArgument;
  // A key that wants the user verified needs the PIN protocol (authenticatorClientPIN: a key agreement and an encrypted PIN), which is
  // not here. Asking without it would only make the authenticator count a failure.
  if (sk_flags & 0x04) return Status::Unsupported;
  const Status opened = open();
  if (opened != Status::Ok) return opened;
  if (capabilities_ & kCapabilityCbor) return assert_ctap2(algorithm, application, key_handle, message_hash, sk_flags, out);
  // A U2F-only authenticator: ECDSA on P-256 is all it has.
  if (algorithm != SecurityKeyAlgorithm::EcdsaP256 || (capabilities_ & kCapabilityNoMsg)) return Status::Unsupported;
  return assert_u2f(application, key_handle, message_hash, sk_flags, out);
}

Status CtapHidDevice::assert_ctap2(SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle, const uint8_t message_hash[32], uint8_t sk_flags,
                                   SecurityKeyAssertion* out) {
  // authenticatorGetAssertion (CTAP 2.1 section 6.2): { 1: rpId, 2: clientDataHash, 3: [ { "id": handle, "type": "public-key" } ],
  // 5: { "up": false } } - the option only for a key made with no-touch-required, since "up" is true when it is left out. (Map keys in
  // CTAP2's canonical order: shorter first, then by bytes.)
  const bool touch = (sk_flags & 0x01) != 0;
  ByteBuffer request(allocator_), reply(allocator_);
  if (!request.put8(kCtapGetAssertion)) [[unlikely]] return Status::OutOfMemory;
  CborWriter w(&request);
  w.map(touch ? 3 : 4);
  w.unsigned_int(1);
  w.text(application);
  w.unsigned_int(2);
  w.bytes(ConstByteView(message_hash, 32));
  w.unsigned_int(3);
  w.array(1);
  w.map(2);
  w.text("id");
  w.bytes(key_handle);
  w.text("type");
  w.text("public-key");
  if (!touch) {
    w.unsigned_int(5);
    w.map(1);
    w.text("up");
    w.boolean(false);
  }
  if (!w.ok) [[unlikely]] return Status::OutOfMemory;
  if (request.size() > kMaxMessage) [[unlikely]] return Status::InvalidArgument;
  Status s = exchange(kCmdCbor, request.view(), &reply, touch_ms_);
  if (s == Status::Busy) {   // nobody touched it: take the request back, so that it stops blinking
    cancel();
    return Status::AccessDenied;
  }
  if (s == Status::InvalidArgument) return Status::IoError;   // (a CTAPHID error to a command the authenticator said it has)
  if (s != Status::Ok) return s;
  const ConstByteView r = reply.view();
  if (r.empty()) [[unlikely]] return Status::IoError;
  switch (r[0]) {
    case kCtapOk:
      break;
    case kCtapNoCredentials:       // another authenticator's key
    case kCtapOperationDenied:     // the user said no
    case kCtapUserActionTimeout:   // nobody touched it
    case kCtapKeepaliveCancel:
      return Status::AccessDenied;
    case kCtapUnsupportedAlgorithm:
    case kCtapPinInvalid:
    case kCtapPinBlocked:
    case kCtapPinAuthInvalid:
    case kCtapPinAuthBlocked:
    case kCtapPinNotSet:
    case kCtapPuatRequired:        // the authenticator always wants a PIN
    case kCtapPinPolicyViolation:
    case kCtapUvBlocked:
    case kCtapUvInvalid:
      return Status::Unsupported;
    case kCtapInvalidCommand:
      // It said CBOR and has no getAssertion: a U2F authenticator with a CTAP2 face. Its U2F side can still sign for an ECDSA key.
      if (algorithm == SecurityKeyAlgorithm::EcdsaP256 && !(capabilities_ & kCapabilityNoMsg)) return assert_u2f(application, key_handle, message_hash, sk_flags, out);
      return Status::Unsupported;
    default:
      return Status::IoError;
  }
  // { 1: credential, 2: authData, 3: signature, ... }: the authenticator data and the signature are what SSH sends on.
  CborReader in(r.subview(1));
  uint8_t major = 0;
  uint64_t count = 0;
  ConstByteView auth_data, signature;
  if (!in.head(&major, &count) || major != 5) [[unlikely]] return Status::IoError;
  for (uint64_t i = 0; i < count; ++i) {
    uint64_t key = 0, length = 0;
    const uint64_t key_at = in.at;
    if (!in.head(&major, &key)) [[unlikely]] return Status::IoError;
    if (major != 0 || (key != 2 && key != 3)) {
      in.at = key_at;
      if (!in.skip() || !in.skip()) [[unlikely]] return Status::IoError;
      continue;
    }
    if (!in.head(&major, &length) || major != 2 || !in.take(length, key == 2 ? &auth_data : &signature)) [[unlikely]] return Status::IoError;
  }
  // The authenticator data: SHA-256(rpId), the flags, the counter. SSH's signature format has no room for more (extensions or attested
  // credential data would follow, with their flag bits set), so more is not a signature a server could check.
  if (auth_data.size() != 37 || (auth_data[32] & 0xC0)) [[unlikely]] return Status::IoError;
  uint8_t application_hash[32];
  crypto::hash(crypto::HashKind::Sha256, bytes_of(application), application_hash);
  if (!crypto::equal_constant_time(auth_data.data(), application_hash, 32)) [[unlikely]] return Status::IoError;
  out->flags = auth_data[32];
  out->counter = get_be32(auth_data.subview(33, 4));
  if (touch && !(out->flags & 0x01)) [[unlikely]] return Status::AccessDenied;
  if (algorithm == SecurityKeyAlgorithm::Ed25519) {
    if (signature.size() != 64) [[unlikely]] return Status::IoError;
    ByteView(out->signature, 64).copy_from(signature);
    return Status::Ok;
  }
  return der_signature_to_raw(signature, out->signature) ? Status::Ok : Status::IoError;
}

Status CtapHidDevice::assert_u2f(StringView application, ConstByteView key_handle, const uint8_t message_hash[32], uint8_t sk_flags, SecurityKeyAssertion* out) {
  // U2F_AUTHENTICATE (FIDO U2F Raw Message Formats 1.2, section 5) as an extended length APDU:
  //   00 02 P1 00 | 00 Lc(2) | challenge (32) | application (32) | handle length (1) | handle | Le 00 00
  // P1 is 3 (the user must be present) or 8 (sign without asking) for a key made with no-touch-required.
  if (key_handle.size() > 255) return Status::AccessDenied;   // (no U2F authenticator made a handle this long)
  const bool touch = (sk_flags & 0x01) != 0;
  ByteBuffer request(allocator_), reply(allocator_);
  const uint32_t body = 32 + 32 + 1 + static_cast<uint32_t>(key_handle.size());
  const uint8_t header[7] = {0x00, 0x02, static_cast<uint8_t>(touch ? 0x03 : 0x08), 0x00, 0x00, static_cast<uint8_t>(body >> 8), static_cast<uint8_t>(body)};
  uint8_t application_hash[32];
  crypto::hash(crypto::HashKind::Sha256, bytes_of(application), application_hash);
  const uint8_t le[2] = {0, 0};
  if (!request.append(ConstByteView(header, 7)) || !request.append(ConstByteView(message_hash, 32)) || !request.append(ConstByteView(application_hash, 32)) ||
      !request.put8(static_cast<uint8_t>(key_handle.size())) || !request.append(key_handle) || !request.append(ConstByteView(le, 2))) [[unlikely]] {
    return Status::OutOfMemory;
  }
  // U2F has no "wait for the touch": the authenticator answers 6985 (conditions not satisfied) at once until it was touched, and the
  // client asks again. (The transport's timed wait for a report that does not come is the pause between two questions.)
  constexpr uint32_t kPollMs = 200;
  for (uint64_t waited = 0;;) {
    const Status s = exchange(kCmdMsg, request.view(), &reply, reply_ms_);
    if (s == Status::Busy || s == Status::InvalidArgument) return Status::IoError;
    if (s != Status::Ok) return s;
    const ConstByteView r = reply.view();
    if (r.size() < 2) [[unlikely]] return Status::IoError;
    const uint32_t status = (uint32_t{r[r.size() - 2]} << 8) | r[r.size() - 1];
    if (status == 0x6985) {
      if (waited >= touch_ms_) return Status::AccessDenied;
      uint8_t unused[kReport];
      const Status paused = transport_.receive_report(ByteView(unused, kReport), kPollMs);
      if (paused != Status::Ok && paused != Status::Busy) [[unlikely]] return paused;
      waited += kPollMs;
      continue;
    }
    if (status == 0x6A80) return Status::AccessDenied;   // wrong data: the handle is not one of this authenticator's (or not for this application)
    if (status == 0x6D00 || status == 0x6E00) return Status::Unsupported;   // (no such instruction: not a U2F authenticator after all)
    if (status != 0x9000 || r.size() < 1 + 4 + 8 + 2) [[unlikely]] return Status::IoError;
    // user presence (1) | counter (4) | signature (X9.62)
    out->flags = r[0] & 0x01;
    out->counter = get_be32(r.subview(1, 4));
    if (touch && !out->flags) [[unlikely]] return Status::AccessDenied;
    return der_signature_to_raw(r.subview(5, r.size() - 7), out->signature) ? Status::Ok : Status::IoError;
  }
}

}  // namespace network
