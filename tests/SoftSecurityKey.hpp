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

// A FIDO authenticator in software, for the tests of security key SSH keys (sk-ssh-ed25519@openssh.com, sk-ecdsa-sha2-nistp256@openssh.com):
// it makes real ECDSA P-256 and Ed25519 signatures over what an authenticator signs (SHA-256(application) || flags || counter || challenge),
// keeps a counter and a user presence flag, and can be reached two ways:
//   softkey::DirectDevice   an ISecurityKeyDevice that asks it directly;
//   softkey::HidTransport   64 byte HID reports: the CTAPHID framing (INIT, MSG, CBOR, CANCEL, KEEPALIVE, ERROR), the U2F authenticate
//                           APDU and CTAP2 authenticatorGetAssertion with its CBOR, written here apart from the client's own code.
// Its key handles are "TCOS" and the 32 byte private key (a real authenticator's is the key wrapped with a secret that never leaves it).
#pragma once
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Ecc.hpp"
#include "Network/Ssh/SshSecurityKey.hpp"

namespace softkey {

using Bytes = std::vector<uint8_t>;
using filesystem::Status;

struct Random final : crypto::IRandom {
  uint64_t state = 0x853C49E6748FEA9Bull;
  bool fill(ByteView out) override {
    for (uint8_t& b : out) {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      b = static_cast<uint8_t>(state >> 24);
    }
    return true;
  }
};

struct Authenticator {
  std::map<Bytes, bool> enrolled;   // key handle -> whether it is an Ed25519 key
  uint32_t counter = 41;
  int touch_after = 0;              // how often the client is put off before the touch comes; -1: nobody ever touches it
  bool wrong_signature = false;     // signs something else than it was asked to
  int signatures = 0;
  Random random;

  void enroll(const Bytes& handle, bool ed25519) { enrolled[handle] = ed25519; }

  // The signature over application_hash || flags || counter || challenge: 64 bytes (Ed25519, or r || s). False for a handle it does not know.
  bool sign(const uint8_t application_hash[32], const Bytes& handle, uint8_t flags, const uint8_t challenge[32], bool* ed25519, uint32_t* count, uint8_t out[64]) {
    const auto found = enrolled.find(handle);
    if (found == enrolled.end() || handle.size() != 36) return false;
    *ed25519 = found->second;
    *count = ++counter;
    uint8_t message[69];
    memcpy(message, application_hash, 32);
    message[32] = flags;
    for (int i = 0; i < 4; ++i) message[33 + i] = static_cast<uint8_t>(*count >> (24 - 8 * i));
    memcpy(message + 37, challenge, 32);
    if (wrong_signature) message[40] ^= 1;
    const uint8_t* key = handle.data() + 4;
    ++signatures;
    if (*ed25519) {
      uint8_t pk[32];
      crypto::ed25519_public_key(key, pk);
      crypto::ed25519_sign(key, pk, ConstByteView(message, 69), out);
      return true;
    }
    uint8_t digest[32];
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(message, 69), digest);
    return crypto::ecdsa_sign(crypto::EcCurve::P256, key, digest, 32, random, out);
  }
};

struct DirectDevice final : network::ISecurityKeyDevice {
  explicit DirectDevice(Authenticator& a) : authenticator(a) {}
  Authenticator& authenticator;
  bool present = true;
  Status get_assertion(network::SecurityKeyAlgorithm algorithm, StringView application, ConstByteView key_handle, const uint8_t message_hash[32], uint8_t sk_flags,
                       network::SecurityKeyAssertion* out) override {
    if (!present) return Status::NoMedia;
    if (sk_flags & 0x04) return Status::Unsupported;
    if ((sk_flags & 0x01) && authenticator.touch_after < 0) return Status::AccessDenied;
    uint8_t application_hash[32];
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(reinterpret_cast<const uint8_t*>(application.data()), application.size()), application_hash);
    bool ed = false;
    out->flags = sk_flags & 0x01;
    if (!authenticator.sign(application_hash, Bytes(key_handle.data(), key_handle.data() + key_handle.size()), out->flags, message_hash, &ed, &out->counter, out->signature)) return Status::AccessDenied;
    return ed == (algorithm == network::SecurityKeyAlgorithm::Ed25519) ? Status::Ok : Status::Unsupported;
  }
};

// ---- a small CBOR decoder (definite lengths), into a tree

struct Cbor {
  enum Kind { Unsigned, Negative, ByteString, Text, Array, Map, Simple } kind = Simple;
  uint64_t number = 0;
  Bytes bytes;
  std::vector<Cbor> items;                        // Array
  std::vector<std::pair<Cbor, Cbor>> entries;     // Map
  std::string text() const { return std::string(bytes.begin(), bytes.end()); }
  const Cbor* at(uint64_t key) const {
    for (const auto& e : entries)
      if (e.first.kind == Unsigned && e.first.number == key) return &e.second;
    return nullptr;
  }
  const Cbor* at(const char* key) const {
    for (const auto& e : entries)
      if (e.first.kind == Text && e.first.text() == key) return &e.second;
    return nullptr;
  }
};
inline bool cbor_decode(const Bytes& in, size_t* at, Cbor* out, int depth = 0) {
  if (depth > 6 || *at >= in.size()) return false;
  const uint8_t first = in[(*at)++];
  const uint8_t major = first >> 5, info = first & 0x1F;
  uint64_t value = info;
  if (info >= 24) {
    if (info > 27) return false;
    const size_t n = size_t{1} << (info - 24);
    if (in.size() - *at < n) return false;
    value = 0;
    for (size_t i = 0; i < n; ++i) value = (value << 8) | in[(*at)++];
  }
  out->number = value;
  switch (major) {
    case 0: out->kind = Cbor::Unsigned; return true;
    case 1: out->kind = Cbor::Negative; return true;
    case 2:
    case 3:
      if (in.size() - *at < value) return false;
      out->kind = major == 2 ? Cbor::ByteString : Cbor::Text;
      out->bytes.assign(in.begin() + *at, in.begin() + *at + value);
      *at += value;
      return true;
    case 4:
      out->kind = Cbor::Array;
      for (uint64_t i = 0; i < value; ++i) {
        out->items.emplace_back();
        if (!cbor_decode(in, at, &out->items.back(), depth + 1)) return false;
      }
      return true;
    case 5:
      out->kind = Cbor::Map;
      for (uint64_t i = 0; i < value; ++i) {
        out->entries.emplace_back();
        if (!cbor_decode(in, at, &out->entries.back().first, depth + 1) || !cbor_decode(in, at, &out->entries.back().second, depth + 1)) return false;
      }
      return true;
    case 7: out->kind = Cbor::Simple; return true;
    default: return false;
  }
}
inline void cbor_head(Bytes* out, uint8_t major, uint64_t value) {
  if (value < 24) { out->push_back(static_cast<uint8_t>((major << 5) | value)); return; }
  const int n = value <= 0xFF ? 1 : value <= 0xFFFF ? 2 : 4;
  out->push_back(static_cast<uint8_t>((major << 5) | (n == 1 ? 24 : n == 2 ? 25 : 26)));
  for (int i = n - 1; i >= 0; --i) out->push_back(static_cast<uint8_t>(value >> (8 * i)));
}

// r || s as X9.62 writes it.
inline Bytes der_signature(const uint8_t raw[64]) {
  Bytes body;
  for (int part = 0; part < 2; ++part) {
    const uint8_t* p = raw + 32 * part;
    size_t n = 32;
    while (n > 1 && *p == 0) { ++p; --n; }
    const bool pad = (*p & 0x80) != 0;
    body.push_back(0x02);
    body.push_back(static_cast<uint8_t>(n + pad));
    if (pad) body.push_back(0);
    body.insert(body.end(), p, p + n);
  }
  Bytes out = {0x30, static_cast<uint8_t>(body.size())};
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

// The authenticator behind a HID interface.
struct HidTransport final : network::ISecurityKeyTransport {
  explicit HidTransport(Authenticator& a) : authenticator(a) {}
  Authenticator& authenticator;
  bool present = true;
  bool ctap2 = true, u2f = true;      // which of its two protocols it has
  bool ed25519_supported = true;      // whether its CTAP2 side has EdDSA
  bool always_pin = false;            // "alwaysUv": every assertion wants a PIN
  bool extensions = false;            // its authenticator data carries extension data (which SSH has no room for)
  int busy = 0;                       // so many requests are answered "channel busy" first
  bool noise = false;                 // packets for another channel come before each answer
  std::function<void(Bytes&)> mangle; // changes an answer's payload before it is sent
  int short_by = 0;                   // the answer's last so many bytes never come (its length says they would)
  // What happened.
  int inits = 0, cancels = 0, requests = 0;
  uint64_t waited_ms = 0;
  std::vector<std::string> seen;
  size_t largest_request = 0;

  bool send_report(ConstByteView report) override {
    if (!present || report.size() != kReportSize) return false;
    const uint32_t channel = (uint32_t{report[0]} << 24) | (uint32_t{report[1]} << 16) | (uint32_t{report[2]} << 8) | report[3];
    if (report[4] & 0x80) {
      incoming_.clear();
      command_ = report[4] & 0x7F;
      channel_in_ = channel;
      expected_ = (size_t{report[5]} << 8) | report[6];
      sequence_ = 0;
      const size_t take = expected_ < 57 ? expected_ : 57;
      incoming_.assign(report.data() + 7, report.data() + 7 + take);
    } else {
      if (channel != channel_in_ || report[4] != sequence_ || incoming_.size() >= expected_) {
        reply(channel, 0x3F, Bytes{0x04});   // invalid sequence
        return true;
      }
      ++sequence_;
      const size_t left = expected_ - incoming_.size(), take = left < 59 ? left : 59;
      incoming_.insert(incoming_.end(), report.data() + 5, report.data() + 5 + take);
    }
    if (incoming_.size() == expected_) process(channel_in_, command_, incoming_);
    return true;
  }

  Status receive_report(ByteView report, uint32_t timeout_ms) override {
    if (!present) return Status::NoMedia;
    if (outgoing_.empty() && waiting_for_touch_) {
      // CTAP2: an authenticator that waits for its user says so every 100 ms.
      waited_ms += 100;
      const Bytes packet = init_packet(waiting_channel_, 0x3B, Bytes{0x02}, 1);
      memcpy(report.data(), packet.data(), kReportSize);
      return Status::Ok;
    }
    if (outgoing_.empty()) {
      waited_ms += timeout_ms;
      return Status::Busy;
    }
    memcpy(report.data(), outgoing_.front().data(), kReportSize);
    outgoing_.pop_front();
    return Status::Ok;
  }

 private:
  static Bytes init_packet(uint32_t channel, uint8_t command, const Bytes& payload, size_t claimed) {
    Bytes p(kReportSize, 0);
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(channel >> (24 - 8 * i));
    p[4] = static_cast<uint8_t>(command | 0x80);
    p[5] = static_cast<uint8_t>(claimed >> 8);
    p[6] = static_cast<uint8_t>(claimed);
    const size_t take = payload.size() < 57 ? payload.size() : 57;
    memcpy(p.data() + 7, payload.data(), take);
    return p;
  }
  void reply(uint32_t channel, uint8_t command, Bytes payload) {
    if (noise) {
      outgoing_.push_back(init_packet(channel ^ 0x55, 0x10, Bytes(20, 0xEE), 20));
      Bytes stray(kReportSize, 0xDD);   // a continuation packet of another channel
      stray[4] = 0;
      outgoing_.push_back(stray);
    }
    if (mangle && command != 0x06 && command != 0x3B && command != 0x3F) mangle(payload);
    const size_t claimed = payload.size();
    if (short_by > 0 && command != 0x06) payload.resize(payload.size() > static_cast<size_t>(short_by) ? payload.size() - short_by : 0);
    outgoing_.push_back(init_packet(channel, command, payload, claimed));
    uint8_t sequence = 0;
    for (size_t at = 57; at < payload.size(); at += 59) {
      Bytes p(kReportSize, 0);
      for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(channel >> (24 - 8 * i));
      p[4] = sequence++;
      const size_t take = payload.size() - at < 59 ? payload.size() - at : 59;
      memcpy(p.data() + 5, payload.data() + at, take);
      outgoing_.push_back(p);
    }
  }
  void keepalives(uint32_t channel, int count) {
    for (int i = 0; i < count; ++i) outgoing_.push_back(init_packet(channel, 0x3B, Bytes{0x02}, 1));
  }

  void process(uint32_t channel, uint8_t command, const Bytes& message) {
    if (message.size() > largest_request) largest_request = message.size();
    if (command == 0x06) {   // INIT: the nonce back, a channel, the versions, the capabilities
      ++inits;
      if (message.size() != 8) { reply(channel, 0x3F, Bytes{0x03}); return; }
      Bytes r = message;
      const uint32_t fresh = 0x01020300u + static_cast<uint32_t>(inits);
      for (int i = 0; i < 4; ++i) r.push_back(static_cast<uint8_t>(fresh >> (24 - 8 * i)));
      r.push_back(2);    // CTAPHID protocol version
      r.push_back(5);
      r.push_back(1);
      r.push_back(2);
      r.push_back(static_cast<uint8_t>(0x01 | (ctap2 ? 0x04 : 0) | (u2f ? 0 : 0x08)));
      channels_.push_back(fresh);
      reply(channel, 0x06, r);
      return;
    }
    bool known = false;
    for (uint32_t c : channels_) known = known || c == channel;
    if (!known) { reply(channel, 0x3F, Bytes{0x0B}); return; }
    if (command == 0x11) {   // CANCEL: what waits for a touch ends as "cancelled"
      ++cancels;
      if (waiting_for_touch_) {
        waiting_for_touch_ = false;
        reply(waiting_channel_, 0x10, Bytes{0x2D});
      }
      return;
    }
    if (busy > 0) {
      --busy;
      reply(channel, 0x3F, Bytes{0x06});
      return;
    }
    ++requests;
    if (command == 0x10 && ctap2) { cbor(channel, message); return; }
    if (command == 0x03 && u2f) { apdu(channel, message); return; }
    reply(channel, 0x3F, Bytes{0x01});   // invalid command
  }

  // CTAP2: authenticatorGetAssertion.
  void cbor(uint32_t channel, const Bytes& message) {
    if (message.empty() || message[0] != 0x02) { seen.push_back("cbor other"); reply(channel, 0x10, Bytes{0x01}); return; }
    Cbor request;
    size_t at = 1;
    if (!cbor_decode(message, &at, &request) || at != message.size() || request.kind != Cbor::Map) { reply(channel, 0x10, Bytes{0x12}); return; }
    const Cbor *rp = request.at(1), *hash = request.at(2), *allow = request.at(3), *options = request.at(5);
    if (!rp || rp->kind != Cbor::Text || !hash || hash->kind != Cbor::ByteString || hash->bytes.size() != 32 || !allow || allow->kind != Cbor::Array || allow->items.size() != 1) {
      reply(channel, 0x10, Bytes{0x14});   // missing parameter
      return;
    }
    const Cbor *id = allow->items[0].at("id"), *type = allow->items[0].at("type");
    if (!id || id->kind != Cbor::ByteString || !type || type->text() != "public-key") { reply(channel, 0x10, Bytes{0x14}); return; }
    // (CTAP2's canonical order: "id" before "type".)
    if (allow->items[0].entries.size() != 2 || allow->items[0].entries[0].first.text() != "id") { reply(channel, 0x10, Bytes{0x12}); return; }
    bool up = true;
    if (options) {
      const Cbor* asked = options->at("up");
      if (asked) up = asked->number == 21;   // (true is the simple value 21, false 20)
    }
    seen.push_back(std::string("getAssertion rp=") + rp->text() + (up ? " up" : " no-up"));
    if (always_pin) { reply(channel, 0x10, Bytes{0x36}); return; }
    const auto enrolled = authenticator.enrolled.find(id->bytes);
    if (enrolled == authenticator.enrolled.end()) { reply(channel, 0x10, Bytes{0x2E}); return; }
    if (enrolled->second && !ed25519_supported) { reply(channel, 0x10, Bytes{0x26}); return; }
    if (up && authenticator.touch_after < 0) {
      waiting_for_touch_ = true;
      waiting_channel_ = channel;
      return;
    }
    if (up) keepalives(channel, authenticator.touch_after);
    uint8_t application_hash[32], raw[64];
    crypto::hash(crypto::HashKind::Sha256, ConstByteView(rp->bytes.data(), rp->bytes.size()), application_hash);
    bool ed = false;
    uint32_t count = 0;
    const uint8_t flags = static_cast<uint8_t>((up ? 0x01 : 0) | (extensions ? 0x80 : 0));
    if (!authenticator.sign(application_hash, id->bytes, flags, hash->bytes.data(), &ed, &count, raw)) { reply(channel, 0x10, Bytes{0x2E}); return; }
    Bytes auth_data(application_hash, application_hash + 32);
    auth_data.push_back(flags);
    for (int i = 0; i < 4; ++i) auth_data.push_back(static_cast<uint8_t>(count >> (24 - 8 * i)));
    if (extensions) { auth_data.push_back(0xA0); }   // an empty CBOR map
    const Bytes signature = ed ? Bytes(raw, raw + 64) : der_signature(raw);
    // { 1: { "id": handle, "type": "public-key" }, 2: authData, 3: signature, 5: 1 }
    Bytes r = {0x00};
    cbor_head(&r, 5, 4);
    cbor_head(&r, 0, 1);
    cbor_head(&r, 5, 2);
    cbor_head(&r, 3, 2); r.push_back('i'); r.push_back('d');
    cbor_head(&r, 2, id->bytes.size()); r.insert(r.end(), id->bytes.begin(), id->bytes.end());
    cbor_head(&r, 3, 4); r.insert(r.end(), {'t', 'y', 'p', 'e'});
    cbor_head(&r, 3, 10); { const std::string t = "public-key"; r.insert(r.end(), t.begin(), t.end()); }
    cbor_head(&r, 0, 2);
    cbor_head(&r, 2, auth_data.size()); r.insert(r.end(), auth_data.begin(), auth_data.end());
    cbor_head(&r, 0, 3);
    cbor_head(&r, 2, signature.size()); r.insert(r.end(), signature.begin(), signature.end());
    cbor_head(&r, 0, 5);
    cbor_head(&r, 0, 1);
    reply(channel, 0x10, r);
  }

  // U2F: the authenticate message as an extended length APDU.
  void apdu(uint32_t channel, const Bytes& m) {
    const auto status = [&](uint16_t sw) { reply(channel, 0x03, Bytes{static_cast<uint8_t>(sw >> 8), static_cast<uint8_t>(sw)}); };
    if (m.size() < 7 || m[0] != 0x00 || m[4] != 0x00) { status(0x6700); return; }
    const size_t lc = (size_t{m[5]} << 8) | m[6];
    if (m[1] != 0x02) { seen.push_back("u2f other"); status(0x6D00); return; }
    if (m.size() != 7 + lc + 2 || lc < 65 || m[7 + 64] != lc - 65) { status(0x6700); return; }
    const uint8_t* challenge = m.data() + 7;
    const uint8_t* application = m.data() + 7 + 32;
    const Bytes handle(m.begin() + 7 + 65, m.begin() + 7 + lc);
    const bool enforce = m[2] == 0x03;
    seen.push_back(std::string("u2f authenticate") + (enforce ? " up" : m[2] == 0x08 ? " no-up" : " ?"));
    if (m[2] != 0x03 && m[2] != 0x08) { status(0x6A80); return; }
    const auto enrolled = authenticator.enrolled.find(handle);
    if (enrolled == authenticator.enrolled.end() || enrolled->second) { status(0x6A80); return; }   // (U2F has ECDSA keys only)
    if (enforce && (authenticator.touch_after < 0 || u2f_put_off_ < authenticator.touch_after)) {
      ++u2f_put_off_;
      status(0x6985);
      return;
    }
    u2f_put_off_ = 0;
    uint8_t raw[64];
    bool ed = false;
    uint32_t count = 0;
    const uint8_t flags = enforce ? 0x01 : 0x00;
    if (!authenticator.sign(application, handle, flags, challenge, &ed, &count, raw)) { status(0x6A80); return; }
    Bytes r = {flags};
    for (int i = 0; i < 4; ++i) r.push_back(static_cast<uint8_t>(count >> (24 - 8 * i)));
    const Bytes signature = der_signature(raw);
    r.insert(r.end(), signature.begin(), signature.end());
    r.push_back(0x90);
    r.push_back(0x00);
    reply(channel, 0x03, r);
  }

  std::deque<Bytes> outgoing_;
  std::vector<uint32_t> channels_;
  Bytes incoming_;
  uint8_t command_ = 0, sequence_ = 0;
  uint32_t channel_in_ = 0, waiting_channel_ = 0;
  size_t expected_ = 0;
  bool waiting_for_touch_ = false;
  int u2f_put_off_ = 0;
};

}  // namespace softkey
