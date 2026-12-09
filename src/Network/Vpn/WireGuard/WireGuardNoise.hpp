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

// WireGuard's cryptography (whitepaper section 5): the Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s handshake from either side, the MAC1/MAC2
// fields and cookie replies, and the transport keys with their counters and replay window. No sockets and no clocks of its own: the
// tunnel (WireGuardTunnel.cpp) gives it times and random bytes, so that the messages can be checked against fixed vectors.
#pragma once
#include <stdint.h>
#include "Crypto/Aead.hpp"
#include "Utility/ArrayView.hpp"

namespace network::vpn::wireguard {

constexpr uint32_t kKeyBytes = 32, kMacBytes = 16, kTagBytes = 16, kTimestampBytes = 12, kCookieBytes = 16, kCookieNonceBytes = 24;
constexpr uint8_t kTypeInitiation = 1, kTypeResponse = 2, kTypeCookieReply = 3, kTypeData = 4;
constexpr uint32_t kInitiationBytes = 148, kResponseBytes = 92, kCookieReplyBytes = 64;
constexpr uint32_t kDataHeaderBytes = 16, kDataOverhead = kDataHeaderBytes + kTagBytes, kPaddingMultiple = 16;

// The protocol's limits (whitepaper 6.1, Linux's messages.h).
constexpr uint64_t kRekeyAfterMessages = uint64_t{1} << 60;
constexpr uint64_t kRejectAfterMessages = ~uint64_t{0} - (uint64_t{1} << 13);   // 2^64 - 2^13 - 1
constexpr uint64_t kRekeyAfterTimeMs = 120000, kRejectAfterTimeMs = 180000, kRekeyAttemptTimeMs = 90000, kRekeyTimeoutMs = 5000;
constexpr uint64_t kKeepaliveTimeoutMs = 10000, kCookieSecretMaxAgeMs = 120000, kCookieSecretLatencyMs = 5000;
constexpr uint32_t kMaxTimerHandshakes = static_cast<uint32_t>(kRekeyAttemptTimeMs / kRekeyTimeoutMs);
constexpr uint32_t kRekeyTimeoutJitterMaxMs = 334;   // retransmissions wait REKEY_TIMEOUT plus 0..333 ms
constexpr uint64_t kInitiationsMinIntervalMs = 1000 / 50;   // at most 50 initiations a second are consumed from a peer

// Overwrites key material (volatile stores, so they are not optimized away).
void wipe(ByteView bytes);

// The two static keys and everything precomputed from them (whitepaper 5.4.1 and 5.4.4).
struct Identity {
  uint8_t private_key[kKeyBytes] = {}, public_key[kKeyBytes] = {};
  uint8_t peer_public[kKeyBytes] = {};
  uint8_t preshared[kKeyBytes] = {};             // all zero without a preshared key
  uint8_t static_static[kKeyBytes] = {};         // DH(S_priv, S_peer)
  uint8_t peer_mac1_key[kKeyBytes] = {};         // HASH("mac1----" || S_peer): MAC1 of what we send
  uint8_t own_mac1_key[kKeyBytes] = {};          // HASH("mac1----" || S_pub): MAC1 of what we receive
  uint8_t peer_cookie_key[kKeyBytes] = {};       // HASH("cookie--" || S_peer): opens the peer's cookie replies
  uint8_t initial_hash_to_peer[kKeyBytes] = {};  // HASH(HASH(C) || IDENTIFIER || S_peer): an initiation we send starts here
  uint8_t initial_hash_to_us[kKeyBytes] = {};    // the same with our public key: an initiation the peer sends starts here

  // Sets the keys. False if the two static keys give an all-zero shared secret (a low-order public key) or are the same key.
  [[nodiscard]] bool set(const uint8_t (&own_private)[32], const uint8_t (&peer)[32], const uint8_t (&psk)[32]);
  void wipe();
};

// The cookie the peer gave us in a cookie reply (whitepaper 5.4.7), and the MAC1 it answers.
struct CookieState {
  uint8_t cookie[kCookieBytes] = {};
  uint64_t received_ms = 0;
  bool valid = false;
  uint8_t last_mac1[kMacBytes] = {};   // the MAC1 of the last handshake message we sent
  bool have_last_mac1 = false;
  void wipe();
};

// Writes MAC1 and MAC2 of a handshake message we send (`message`: the whole message, its last 32 bytes the two MACs), and remembers MAC1
// for a cookie reply. MAC2 is the cookie's MAC while the cookie is younger than 115 s (COOKIE_SECRET_MAX_AGE - COOKIE_SECRET_LATENCY), else zero.
void write_macs(ByteView message, const Identity& identity, CookieState* cookie, uint64_t now_ms);
// True if MAC1 of a handshake message we received (whole) is right for our public key. MAC2 is not checked: a client is never under load.
[[nodiscard]] bool check_mac1(ConstByteView message, const Identity& identity);
// Opens a cookie reply (64 bytes) to the handshake message whose MAC1 we sent last. False (nothing changes) if it does not decrypt, or we sent
// nothing it can answer. The cookie is taken once per MAC1 sent.
[[nodiscard]] bool consume_cookie_reply(ConstByteView message, const Identity& identity, CookieState* cookie, uint64_t now_ms);

// TAI64N (12 bytes) for seconds since 1970 and nanoseconds.
void tai64n(uint64_t unix_seconds, uint32_t nanoseconds, uint8_t (&out)[kTimestampBytes]);

// A handshake in progress (whitepaper 5.4.2 to 5.4.4).
struct Handshake {
  enum class State : uint8_t { Zeroed, InitiationCreated, InitiationConsumed, ResponseCreated, ResponseConsumed };
  State state = State::Zeroed;
  uint8_t chaining[kKeyBytes] = {}, hash[kKeyBytes] = {};
  uint8_t ephemeral_private[kKeyBytes] = {};
  uint8_t remote_ephemeral[kKeyBytes] = {};
  uint32_t local_index = 0, remote_index = 0;
  uint8_t timestamp[kTimestampBytes] = {};   // (responder: what the peer's initiation carried)
  void wipe();
};

// Initiator: the handshake initiation (148 bytes into `out`, MACs zero: write_macs() next) with `ephemeral_private` (32 random bytes),
// our index for the session and the TAI64N timestamp. False if a DH result is zero.
[[nodiscard]] bool create_initiation(const Identity& identity, Handshake* handshake, const uint8_t (&ephemeral_private)[32], uint32_t local_index,
                                     const uint8_t (&timestamp)[kTimestampBytes], ByteView out);
// Initiator: reads the response (92 bytes, MAC1 already checked, its receiver index ours) into `handshake` (state ResponseConsumed). False
// if it does not authenticate (a wrong preshared key, or not from the peer): `handshake` is then unchanged.
[[nodiscard]] bool consume_response(const Identity& identity, Handshake* handshake, ConstByteView message);
// Responder: reads an initiation (148 bytes, MAC1 already checked) into a fresh handshake `out` (state InitiationConsumed, with the peer's
// timestamp). False if it does not authenticate or is not from the configured peer. The caller checks the timestamp is newer than the last
// one taken and the rate before keeping it.
[[nodiscard]] bool consume_initiation(const Identity& identity, ConstByteView message, Handshake* out);
// Responder: the response (92 bytes into `out`, MACs zero) to a consumed initiation. False if a DH result is zero.
[[nodiscard]] bool create_response(const Identity& identity, Handshake* handshake, const uint8_t (&ephemeral_private)[32], uint32_t local_index, ByteView out);
// The transport keys of a finished handshake (ResponseConsumed or ResponseCreated): the initiator sends with the first KDF output and the
// responder receives with it. Wipes the handshake (state Zeroed) afterwards.
void derive_keys(Handshake* handshake, uint8_t (&send_key)[32], uint8_t (&receive_key)[32]);

// Linux's replay window (RFC 6479): a counter accepted once, within the last 8128 of the greatest seen.
class ReplayWindow {
 public:
  static constexpr uint32_t kBits = 8192, kWords = kBits / 64, kWindow = kBits - 64;
  // True if `counter` was not seen and is still inside the window (it is then marked); false for a replay, a counter too old, or one at
  // or past REJECT_AFTER_MESSAGES. Call only for a packet that authenticated.
  [[nodiscard]] bool check_and_mark(uint64_t counter);
  uint64_t greatest() const { return greatest_; }   // one past the greatest counter accepted (0: none)

 private:
  uint64_t greatest_ = 0;
  uint64_t bits_[kWords] = {};
};

// The transport keys of one session (whitepaper 5.4.6).
class Keypair {
 public:
  Keypair(const uint8_t (&send_key)[32], const uint8_t (&receive_key)[32], bool initiator, uint32_t local_index, uint32_t remote_index, uint64_t created_ms);
  ~Keypair();
  Keypair(const Keypair&) = delete;
  Keypair& operator=(const Keypair&) = delete;

  bool initiator() const { return initiator_; }
  uint32_t local_index() const { return local_index_; }
  uint32_t remote_index() const { return remote_index_; }
  uint64_t created_ms() const { return created_ms_; }
  uint64_t send_counter() const { return send_counter_; }
  uint64_t receive_counter() const { return replay_.greatest(); }
  // Usable for sending / receiving at `now_ms`: younger than REJECT_AFTER_TIME and with counters left.
  bool can_send(uint64_t now_ms) const { return now_ms - created_ms_ < kRejectAfterTimeMs && send_counter_ < kRejectAfterMessages; }
  bool can_receive(uint64_t now_ms) const { return now_ms - created_ms_ < kRejectAfterTimeMs && replay_.greatest() < kRejectAfterMessages; }

  // The size of the data message for an inner packet of `length` bytes under `mtu`: padded to 16 bytes, but not past the MTU.
  static uint32_t message_size(uint32_t length, uint32_t mtu);
  // Seals `packet` into a transport data message in `out` with the next counter (16-byte header, the packet padded with zeros to
  // `padded_length`, the tag). Returns the message's length; 0 if the counter is spent or `out` is too small.
  [[nodiscard]] uint32_t seal(ConstByteView packet, uint32_t padded_length, ByteView out);
  // Opens a transport data message in place (header already matched to this keypair). True with the plaintext (still padded) in
  // *plain if it authenticated and its counter is new; false for a forgery, a replay, or a counter out of the window.
  [[nodiscard]] bool open(ByteView message, ConstByteView* plain);

 private:
  crypto::ChaCha20Poly1305 send_, receive_;
  uint64_t send_counter_ = 0;
  ReplayWindow replay_;
  uint64_t created_ms_;
  uint32_t local_index_, remote_index_;
  bool initiator_;
};

}  // namespace network::vpn::wireguard
