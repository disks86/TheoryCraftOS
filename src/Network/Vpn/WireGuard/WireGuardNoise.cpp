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

#include "Network/Vpn/WireGuard/WireGuardNoise.hpp"
#include "Crypto/Blake2s.hpp"
#include "Crypto/Crypto.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::wireguard {

namespace {

constexpr const char kConstruction[] = "Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s";
constexpr const char kIdentifier[] = "WireGuard v1 zx2c4 Jason@zx2c4.com";
constexpr const char kLabelMac1[] = "mac1----";
constexpr const char kLabelCookie[] = "cookie--";

// Message layouts (offsets into the message).
constexpr uint32_t kInitSender = 4, kInitEphemeral = 8, kInitStatic = 40, kInitTimestamp = 88, kInitStaticBytes = kKeyBytes + kTagBytes,
                   kInitTimestampBytes = kTimestampBytes + kTagBytes;
constexpr uint32_t kRespSender = 4, kRespReceiver = 8, kRespEphemeral = 12, kRespEmpty = 44;
constexpr uint32_t kCookieReceiver = 4, kCookieNonce = 8, kCookieSealed = 32;

ConstByteView label(const char* text) { return text_bytes(text); }

uint32_t load_le32(ConstByteView p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
uint64_t load_le64(ConstByteView p) { return uint64_t{load_le32(p.first(4))} | (uint64_t{load_le32(p.subview(4, 4))} << 32); }

// HASH(a || b) into `out` (which may be `a`: both are read before it is written).
void hash2(ConstByteView a, ConstByteView b, ByteView out) {
  crypto::Blake2s h;
  h.update(a);
  h.update(b);
  h.finish(out);
}
void mix_hash(uint8_t (&hash)[kKeyBytes], ConstByteView data) { hash2(ConstByteView(hash), data, ByteView(hash)); }

// KDF_n(key, input) (whitepaper 5.4): n chained 32-byte outputs. The first replaces `chaining`.
void kdf1(uint8_t (&chaining)[kKeyBytes], ConstByteView input) {
  uint8_t out[kKeyBytes];
  (void)crypto::hkdf_blake2s(ConstByteView(chaining), input, ConstByteView(), ByteView(out));
  ByteView(chaining).copy_from(ConstByteView(out));
  wipe(ByteView(out));
}
void kdf2(uint8_t (&chaining)[kKeyBytes], ConstByteView input, uint8_t (&second)[kKeyBytes]) {
  uint8_t out[2 * kKeyBytes];
  (void)crypto::hkdf_blake2s(ConstByteView(chaining), input, ConstByteView(), ByteView(out));
  ByteView(chaining).copy_from(ConstByteView(out).first(kKeyBytes));
  ByteView(second).copy_from(ConstByteView(out).subview(kKeyBytes, kKeyBytes));
  wipe(ByteView(out));
}
void kdf3(uint8_t (&chaining)[kKeyBytes], ConstByteView input, uint8_t (&second)[kKeyBytes], uint8_t (&third)[kKeyBytes]) {
  uint8_t out[3 * kKeyBytes];
  (void)crypto::hkdf_blake2s(ConstByteView(chaining), input, ConstByteView(), ByteView(out));
  ByteView(chaining).copy_from(ConstByteView(out).first(kKeyBytes));
  ByteView(second).copy_from(ConstByteView(out).subview(kKeyBytes, kKeyBytes));
  ByteView(third).copy_from(ConstByteView(out).subview(2 * kKeyBytes, kKeyBytes));
  wipe(ByteView(out));
}

// AEAD(key, counter 0, ...) of the handshake: `sealed` holds the plaintext's room followed by the 16-byte tag.
void seal_zero(const uint8_t (&key)[kKeyBytes], ConstByteView plain, ConstByteView aad, ByteView sealed) {
  const uint8_t nonce[12] = {};
  crypto::ChaCha20Poly1305 aead;
  (void)aead.set_key(ConstByteView(key));
  const ByteView data = sealed.first(plain.size());
  data.copy_from(plain);
  aead.seal(nonce, aad, data, sealed.subview(plain.size(), kTagBytes).data());
  aead.wipe();
}
// Opens `sealed` (plaintext then tag) into `plain` (sealed.size() - 16 bytes). False if it does not authenticate.
[[nodiscard]] bool open_zero(const uint8_t (&key)[kKeyBytes], ConstByteView sealed, ConstByteView aad, ByteView plain) {
  const uint8_t nonce[12] = {};
  const uint64_t n = sealed.size() - kTagBytes;
  plain.first(n).copy_from(sealed.first(n));
  crypto::ChaCha20Poly1305 aead;
  (void)aead.set_key(ConstByteView(key));
  const bool good = aead.open(nonce, aad, plain.first(n), sealed.subview(n, kTagBytes).data());
  aead.wipe();
  return good;
}

void initial_chaining(uint8_t (&out)[kKeyBytes]) { crypto::blake2s(kKeyBytes, ConstByteView(), label(kConstruction), ByteView(out)); }

// HASH(HASH(HASH(CONSTRUCTION) || IDENTIFIER) || responder's static public key): where both sides' hash starts.
void initial_hash(const uint8_t (&responder_public)[kKeyBytes], uint8_t (&out)[kKeyBytes]) {
  uint8_t chaining[kKeyBytes];
  initial_chaining(chaining);
  hash2(ConstByteView(chaining), label(kIdentifier), ByteView(out));
  mix_hash(out, ConstByteView(responder_public));
}

[[nodiscard]] bool dh(const uint8_t (&private_key)[kKeyBytes], ConstByteView peer_public, uint8_t (&out)[kKeyBytes]) {
  uint8_t peer[kKeyBytes];
  ByteView(peer).copy_from(peer_public.first(kKeyBytes));
  return crypto::x25519_shared_secret(private_key, peer, out);
}

}  // namespace

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// ---------------------------------------------------------------------------------------------------------------- identity, MACs, cookies

bool Identity::set(const uint8_t (&own_private)[32], const uint8_t (&peer)[32], const uint8_t (&psk)[32]) {
  wipe();
  ByteView(private_key).copy_from(ConstByteView(own_private));
  crypto::x25519_public_key(private_key, public_key);
  ByteView(peer_public).copy_from(ConstByteView(peer));
  ByteView(preshared).copy_from(ConstByteView(psk));
  if (crypto::equal_constant_time(public_key, peer_public, kKeyBytes) || !crypto::x25519_shared_secret(private_key, peer_public, static_static)) [[unlikely]] {
    wipe();
    return false;
  }
  hash2(label(kLabelMac1), ConstByteView(peer_public), ByteView(peer_mac1_key));
  hash2(label(kLabelMac1), ConstByteView(public_key), ByteView(own_mac1_key));
  hash2(label(kLabelCookie), ConstByteView(peer_public), ByteView(peer_cookie_key));
  initial_hash(peer_public, initial_hash_to_peer);
  initial_hash(public_key, initial_hash_to_us);
  return true;
}

void Identity::wipe() {
  wireguard::wipe(ByteView(private_key));
  wireguard::wipe(ByteView(public_key));
  wireguard::wipe(ByteView(peer_public));
  wireguard::wipe(ByteView(preshared));
  wireguard::wipe(ByteView(static_static));
  wireguard::wipe(ByteView(peer_mac1_key));
  wireguard::wipe(ByteView(own_mac1_key));
  wireguard::wipe(ByteView(peer_cookie_key));
  wireguard::wipe(ByteView(initial_hash_to_peer));
  wireguard::wipe(ByteView(initial_hash_to_us));
}

void CookieState::wipe() {
  wireguard::wipe(ByteView(cookie));
  wireguard::wipe(ByteView(last_mac1));
  valid = have_last_mac1 = false;
  received_ms = 0;
}

void write_macs(ByteView message, const Identity& identity, CookieState* cookie, uint64_t now_ms) {
  const uint64_t n = message.size();
  const ByteView mac1 = message.subview(n - 2 * kMacBytes, kMacBytes), mac2 = message.subview(n - kMacBytes, kMacBytes);
  crypto::blake2s(kMacBytes, ConstByteView(identity.peer_mac1_key), ConstByteView(message.first(n - 2 * kMacBytes)), mac1);
  ByteView(cookie->last_mac1).copy_from(ConstByteView(mac1));
  cookie->have_last_mac1 = true;
  if (cookie->valid && now_ms - cookie->received_ms < kCookieSecretMaxAgeMs - kCookieSecretLatencyMs)
    crypto::blake2s(kMacBytes, ConstByteView(cookie->cookie), ConstByteView(message.first(n - kMacBytes)), mac2);
  else
    mac2.fill(0);
}

bool check_mac1(ConstByteView message, const Identity& identity) {
  if (message.size() < 2 * kMacBytes) [[unlikely]] return false;
  const uint64_t n = message.size();
  uint8_t expected[kMacBytes];
  crypto::blake2s(kMacBytes, ConstByteView(identity.own_mac1_key), message.first(n - 2 * kMacBytes), ByteView(expected));
  return crypto::equal_constant_time(expected, message.subview(n - 2 * kMacBytes, kMacBytes).data(), kMacBytes);
}

bool consume_cookie_reply(ConstByteView message, const Identity& identity, CookieState* cookie, uint64_t now_ms) {
  if (message.size() != kCookieReplyBytes || message[0] != kTypeCookieReply || !cookie->have_last_mac1) [[unlikely]] return false;
  uint8_t nonce[kCookieNonceBytes], value[kCookieBytes];
  ByteView(nonce).copy_from(message.subview(kCookieNonce, kCookieNonceBytes));
  ByteView(value).copy_from(message.subview(kCookieSealed, kCookieBytes));
  crypto::XChaCha20Poly1305 aead;
  (void)aead.set_key(ConstByteView(identity.peer_cookie_key));
  if (!aead.open(nonce, ConstByteView(cookie->last_mac1), ByteView(value), message.subview(kCookieSealed + kCookieBytes, kTagBytes).data())) [[unlikely]] {
    return false;
  }
  ByteView(cookie->cookie).copy_from(ConstByteView(value));
  wipe(ByteView(value));
  cookie->received_ms = now_ms;
  cookie->valid = true;
  cookie->have_last_mac1 = false;
  return true;
}

void tai64n(uint64_t unix_seconds, uint32_t nanoseconds, uint8_t (&out)[kTimestampBytes]) {
  ByteWriter w{ByteView(out)};
  w.be32(static_cast<uint32_t>((0x400000000000000Aull + unix_seconds) >> 32));
  w.be32(static_cast<uint32_t>(0x400000000000000Aull + unix_seconds));
  w.be32(nanoseconds);
}

// ---------------------------------------------------------------------------------------------------------------- the handshake

void Handshake::wipe() {
  wireguard::wipe(ByteView(chaining));
  wireguard::wipe(ByteView(hash));
  wireguard::wipe(ByteView(ephemeral_private));
  wireguard::wipe(ByteView(remote_ephemeral));
  wireguard::wipe(ByteView(timestamp));
  local_index = remote_index = 0;
  state = State::Zeroed;
}

bool create_initiation(const Identity& identity, Handshake* handshake, const uint8_t (&ephemeral_private)[32], uint32_t local_index,
                       const uint8_t (&timestamp)[kTimestampBytes], ByteView out) {
  if (out.size() != kInitiationBytes) [[unlikely]] return false;
  Handshake h;
  initial_chaining(h.chaining);
  ByteView(h.hash).copy_from(ConstByteView(identity.initial_hash_to_peer));
  ByteView(h.ephemeral_private).copy_from(ConstByteView(ephemeral_private));
  uint8_t ephemeral_public[kKeyBytes], shared[kKeyBytes], key[kKeyBytes];
  crypto::x25519_public_key(h.ephemeral_private, ephemeral_public);

  out.fill(0);
  out[0] = kTypeInitiation;
  ByteWriter(out.subview(kInitSender, 4)).le32(local_index);
  out.subview(kInitEphemeral, kKeyBytes).copy_from(ConstByteView(ephemeral_public));
  // C = KDF1(C, E_pub); H = HASH(H || E_pub)
  kdf1(h.chaining, ConstByteView(ephemeral_public));
  mix_hash(h.hash, ConstByteView(ephemeral_public));
  // (C, k) = KDF2(C, DH(E_priv, S_peer)); static = AEAD(k, 0, S_pub, H); H = HASH(H || static)
  bool good = dh(h.ephemeral_private, ConstByteView(identity.peer_public), shared);
  if (good) {
    kdf2(h.chaining, ConstByteView(shared), key);
    seal_zero(key, ConstByteView(identity.public_key), ConstByteView(h.hash), out.subview(kInitStatic, kInitStaticBytes));
    mix_hash(h.hash, ConstByteView(out.subview(kInitStatic, kInitStaticBytes)));
    // (C, k) = KDF2(C, DH(S_priv, S_peer)); timestamp = AEAD(k, 0, TAI64N, H); H = HASH(H || timestamp)
    kdf2(h.chaining, ConstByteView(identity.static_static), key);
    seal_zero(key, ConstByteView(timestamp), ConstByteView(h.hash), out.subview(kInitTimestamp, kInitTimestampBytes));
    mix_hash(h.hash, ConstByteView(out.subview(kInitTimestamp, kInitTimestampBytes)));
    h.local_index = local_index;
    h.state = Handshake::State::InitiationCreated;
    *handshake = h;
  }
  wipe(ByteView(shared));
  wipe(ByteView(key));
  h.wipe();
  return good;
}

bool consume_response(const Identity& identity, Handshake* handshake, ConstByteView message) {
  if (message.size() != kResponseBytes || message[0] != kTypeResponse || handshake->state != Handshake::State::InitiationCreated) [[unlikely]] return false;
  Handshake h = *handshake;
  const ConstByteView ephemeral = message.subview(kRespEphemeral, kKeyBytes);
  uint8_t shared[kKeyBytes], tau[kKeyBytes], key[kKeyBytes], empty[1];
  // C = KDF1(C, E_r); H = HASH(H || E_r); C = KDF1(C, DH(E_priv, E_r)); C = KDF1(C, DH(S_priv, E_r))
  kdf1(h.chaining, ephemeral);
  mix_hash(h.hash, ephemeral);
  bool good = dh(h.ephemeral_private, ephemeral, shared);
  if (good) {
    kdf1(h.chaining, ConstByteView(shared));
    good = dh(identity.private_key, ephemeral, shared);
  }
  if (good) {
    kdf1(h.chaining, ConstByteView(shared));
    // (C, tau, k) = KDF3(C, Q); H = HASH(H || tau); empty = AEAD(k, 0, "", H); H = HASH(H || empty)
    kdf3(h.chaining, ConstByteView(identity.preshared), tau, key);
    mix_hash(h.hash, ConstByteView(tau));
    good = open_zero(key, message.subview(kRespEmpty, kTagBytes), ConstByteView(h.hash), ByteView(empty, 0));
  }
  if (good) {
    mix_hash(h.hash, message.subview(kRespEmpty, kTagBytes));
    ByteView(h.remote_ephemeral).copy_from(ephemeral);
    h.remote_index = load_le32(message.subview(kRespSender, 4));
    h.state = Handshake::State::ResponseConsumed;
    *handshake = h;
  }
  wipe(ByteView(shared));
  wipe(ByteView(tau));
  wipe(ByteView(key));
  h.wipe();
  return good;
}

bool consume_initiation(const Identity& identity, ConstByteView message, Handshake* out) {
  if (message.size() != kInitiationBytes || message[0] != kTypeInitiation) [[unlikely]] return false;
  Handshake h;
  initial_chaining(h.chaining);
  ByteView(h.hash).copy_from(ConstByteView(identity.initial_hash_to_us));
  const ConstByteView ephemeral = message.subview(kInitEphemeral, kKeyBytes);
  uint8_t shared[kKeyBytes], key[kKeyBytes], peer_static[kKeyBytes];
  kdf1(h.chaining, ephemeral);
  mix_hash(h.hash, ephemeral);
  bool good = dh(identity.private_key, ephemeral, shared);
  if (good) {
    kdf2(h.chaining, ConstByteView(shared), key);
    good = open_zero(key, message.subview(kInitStatic, kInitStaticBytes), ConstByteView(h.hash), ByteView(peer_static)) &&
           crypto::equal_constant_time(peer_static, identity.peer_public, kKeyBytes);
  }
  if (good) {
    mix_hash(h.hash, message.subview(kInitStatic, kInitStaticBytes));
    kdf2(h.chaining, ConstByteView(identity.static_static), key);
    good = open_zero(key, message.subview(kInitTimestamp, kInitTimestampBytes), ConstByteView(h.hash), ByteView(h.timestamp));
  }
  if (good) {
    mix_hash(h.hash, message.subview(kInitTimestamp, kInitTimestampBytes));
    ByteView(h.remote_ephemeral).copy_from(ephemeral);
    h.remote_index = load_le32(message.subview(kInitSender, 4));
    h.state = Handshake::State::InitiationConsumed;
    *out = h;
  }
  wipe(ByteView(shared));
  wipe(ByteView(key));
  h.wipe();
  return good;
}

bool create_response(const Identity& identity, Handshake* handshake, const uint8_t (&ephemeral_private)[32], uint32_t local_index, ByteView out) {
  if (out.size() != kResponseBytes || handshake->state != Handshake::State::InitiationConsumed) [[unlikely]] return false;
  Handshake h = *handshake;
  ByteView(h.ephemeral_private).copy_from(ConstByteView(ephemeral_private));
  uint8_t ephemeral_public[kKeyBytes], shared[kKeyBytes], tau[kKeyBytes], key[kKeyBytes];
  crypto::x25519_public_key(h.ephemeral_private, ephemeral_public);
  out.fill(0);
  out[0] = kTypeResponse;
  ByteWriter(out.subview(kRespSender, 8)).le32(local_index);
  ByteWriter(out.subview(kRespReceiver, 4)).le32(h.remote_index);
  out.subview(kRespEphemeral, kKeyBytes).copy_from(ConstByteView(ephemeral_public));
  kdf1(h.chaining, ConstByteView(ephemeral_public));
  mix_hash(h.hash, ConstByteView(ephemeral_public));
  bool good = dh(h.ephemeral_private, ConstByteView(h.remote_ephemeral), shared);
  if (good) {
    kdf1(h.chaining, ConstByteView(shared));
    good = dh(h.ephemeral_private, ConstByteView(identity.peer_public), shared);
  }
  if (good) {
    kdf1(h.chaining, ConstByteView(shared));
    kdf3(h.chaining, ConstByteView(identity.preshared), tau, key);
    mix_hash(h.hash, ConstByteView(tau));
    seal_zero(key, ConstByteView(), ConstByteView(h.hash), out.subview(kRespEmpty, kTagBytes));
    mix_hash(h.hash, ConstByteView(out.subview(kRespEmpty, kTagBytes)));
    h.local_index = local_index;
    h.state = Handshake::State::ResponseCreated;
    *handshake = h;
  }
  wipe(ByteView(shared));
  wipe(ByteView(tau));
  wipe(ByteView(key));
  h.wipe();
  return good;
}

void derive_keys(Handshake* handshake, uint8_t (&send_key)[32], uint8_t (&receive_key)[32]) {
  uint8_t first[kKeyBytes], second[kKeyBytes];
  ByteView(first).copy_from(ConstByteView(handshake->chaining));
  kdf2(first, ConstByteView(), second);
  const bool initiator = handshake->state == Handshake::State::ResponseConsumed;
  ByteView(send_key).copy_from(ConstByteView(initiator ? first : second));
  ByteView(receive_key).copy_from(ConstByteView(initiator ? second : first));
  wipe(ByteView(first));
  wipe(ByteView(second));
  handshake->wipe();
}

// ---------------------------------------------------------------------------------------------------------------- transport

bool ReplayWindow::check_and_mark(uint64_t counter) {
  if (greatest_ >= kRejectAfterMessages + 1 || counter >= kRejectAfterMessages) [[unlikely]] return false;
  ++counter;   // (counted from 1: greatest_ 0 means none yet)
  if (kWindow + counter < greatest_) return false;
  uint64_t index = counter >> 6;
  if (counter > greatest_) {
    // The window slides: the words it moves past are cleared (all of them if it jumped farther than the bitmap).
    const uint64_t current = greatest_ >> 6;
    const uint64_t top = index - current < kWords ? index - current : kWords;
    for (uint64_t i = 1; i <= top; ++i) bits_[(i + current) & (kWords - 1)] = 0;
    greatest_ = counter;
  }
  index &= kWords - 1;
  const uint64_t bit = uint64_t{1} << (counter & 63);
  if (bits_[index] & bit) return false;
  bits_[index] |= bit;
  return true;
}

Keypair::Keypair(const uint8_t (&send_key)[32], const uint8_t (&receive_key)[32], bool initiator, uint32_t local_index, uint32_t remote_index,
                 uint64_t created_ms)
    : created_ms_(created_ms), local_index_(local_index), remote_index_(remote_index), initiator_(initiator) {
  (void)send_.set_key(ConstByteView(send_key));
  (void)receive_.set_key(ConstByteView(receive_key));
}

Keypair::~Keypair() {
  send_.wipe();
  receive_.wipe();
}

uint32_t Keypair::message_size(uint32_t length, uint32_t mtu) {
  const uint32_t rounded = (length + kPaddingMultiple - 1) & ~(kPaddingMultiple - 1);
  const uint32_t padded = rounded > mtu ? (length > mtu ? length : mtu) : rounded;
  return kDataOverhead + padded;
}

uint32_t Keypair::seal(ConstByteView packet, uint32_t padded_length, ByteView out) {
  const uint64_t total = uint64_t{kDataOverhead} + padded_length;
  if (send_counter_ >= kRejectAfterMessages || padded_length < packet.size() || total > out.size()) [[unlikely]] return 0;
  const uint64_t counter = send_counter_++;
  ByteWriter w(out);
  w.u8(kTypeData);
  w.zeros(3);
  w.le32(remote_index_);
  w.le64(counter);
  const ByteView data = out.subview(kDataHeaderBytes, padded_length);
  data.copy_from(packet);
  data.subview(packet.size()).fill(0);
  uint8_t nonce[12] = {};
  ByteWriter(ByteView(nonce).subview(4)).le64(counter);
  send_.seal(nonce, ConstByteView(), data, out.subview(kDataHeaderBytes + padded_length, kTagBytes).data());
  return static_cast<uint32_t>(total);
}

bool Keypair::open(ByteView message, ConstByteView* plain) {
  if (message.size() < kDataOverhead || message[0] != kTypeData) [[unlikely]] return false;
  const uint64_t counter = load_le64(ConstByteView(message).subview(8, 8));
  if (counter >= kRejectAfterMessages) [[unlikely]] return false;
  uint8_t nonce[12] = {};
  ByteWriter(ByteView(nonce).subview(4)).le64(counter);
  const uint64_t n = message.size() - kDataOverhead;
  const ByteView data = message.subview(kDataHeaderBytes, n);
  if (!receive_.open(nonce, ConstByteView(), data, message.subview(kDataHeaderBytes + n, kTagBytes).data())) [[unlikely]] return false;
  if (!replay_.check_and_mark(counter)) [[unlikely]] return false;
  *plain = ConstByteView(data);
  return true;
}

}  // namespace network::vpn::wireguard
