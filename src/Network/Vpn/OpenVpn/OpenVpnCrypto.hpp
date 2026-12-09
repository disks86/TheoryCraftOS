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

// OpenVPN 2.x cryptography (as OpenVPN 2.4 to 2.6 do it): the key files (static keys for tls-auth / tls-crypt, tls-crypt-v2 client keys),
// the key method 2 PRF, the data channel (AEAD: AES-GCM and ChaCha20-Poly1305; CBC with an HMAC: AES-CBC and Blowfish), its replay window,
// and the control channel wrappings (tls-auth's HMAC, tls-crypt's AES-256-CTR with HMAC-SHA-256, tls-crypt-v2's client key).
//
// Key material is OpenVPN's "struct key2": two keys of 128 bytes, each a 64-byte cipher key and a 64-byte HMAC key, of which the first
// (cipher key size) and (digest size) bytes are used. Which key encrypts in which direction:
//   data channel: the client sends with key 0 and receives with key 1 (the server the other way round);
//   tls-crypt / tls-crypt-v2: the client sends with key 1 and receives with key 0;
//   tls-auth: key-direction 0 sends with 0, receives with 1; key-direction 1 the other way round; none: key 0 both ways.
#pragma once
#include "Crypto/Aead.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Random.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn::openvpn {

constexpr uint32_t kKeyBytes = 128, kKey2Bytes = 256, kCipherKeyMax = 64, kHmacKeyMax = 64, kSessionIdBytes = 8;

// Two OpenVPN keys (struct key2's keys). Wiped when it goes away.
struct Key2 {
  uint8_t bytes[kKey2Bytes] = {};
  ~Key2() { wipe(); }
  void wipe() { ByteView(bytes).fill(0); }
  ConstByteView cipher(uint32_t key) const { return ConstByteView(bytes).subview(key * kKeyBytes, kCipherKeyMax); }
  ConstByteView hmac(uint32_t key) const { return ConstByteView(bytes).subview(key * kKeyBytes + kCipherKeyMax, kHmacKeyMax); }
};

// "-----BEGIN OpenVPN Static key V1-----", 256 bytes in hexadecimal, "-----END OpenVPN Static key V1-----" (comment lines starting with
// '#' allowed): what --genkey writes for tls-auth and tls-crypt. False for anything else.
[[nodiscard]] bool parse_static_key(StringView text, Key2* out);
// "-----BEGIN OpenVPN tls-crypt-v2 client key-----": base64 of Kc (256 bytes) and WKc (the client key wrapped by the server, which ends with
// its own length as a big-endian u16). False for anything else.
[[nodiscard]] bool parse_tls_crypt_v2_client_key(StringView text, Key2* kc, ByteBuffer* wkc);

// The TLS 1.0 PRF (RFC 2246 5: P_MD5 of the first half of the secret XOR P_SHA1 of the second, the halves overlapping by a byte when the
// length is odd) over the seed label | client_seed | server_seed [| client_sid | server_sid]: OpenVPN's openvpn_PRF.
void openvpn_prf(ConstByteView secret, StringView label, ConstByteView client_seed, ConstByteView server_seed, ConstByteView client_sid, ConstByteView server_sid,
                 ByteView out);

// The data channel ciphers and digests.
enum class Cipher : uint8_t { Aes128Gcm, Aes192Gcm, Aes256Gcm, ChaCha20Poly1305, Aes128Cbc, Aes192Cbc, Aes256Cbc, BfCbc };
enum class Digest : uint8_t { None, Md5, Sha1, Sha224, Sha256, Sha384, Sha512 };
// OpenVPN's names, any case ("AES-256-GCM", "aes-256-gcm", "CHACHA20-POLY1305", "BF-CBC", "SHA256", "SHA1", "none").
[[nodiscard]] bool parse_cipher(StringView name, Cipher* out);
[[nodiscard]] bool parse_digest(StringView name, Digest* out);
const char* cipher_name(Cipher cipher);
const char* digest_name(Digest digest);
constexpr bool cipher_is_aead(Cipher c) { return c == Cipher::Aes128Gcm || c == Cipher::Aes192Gcm || c == Cipher::Aes256Gcm || c == Cipher::ChaCha20Poly1305; }
uint32_t cipher_key_bytes(Cipher cipher);
uint32_t cipher_block_bytes(Cipher cipher);   // the CBC block (and IV) size; 0 for AEAD
uint32_t digest_bytes(Digest digest);         // 0 for None
crypto::HashKind digest_hash(Digest digest);

// Blowfish (Schneier 1993) with a key of 4 to 56 bytes (OpenVPN's BF-CBC uses 16), and CBC over whole blocks in place.
class Blowfish {
 public:
  ~Blowfish();
  [[nodiscard]] bool set_key(ConstByteView key);
  void encrypt_block(uint32_t& left, uint32_t& right) const;
  void decrypt_block(uint32_t& left, uint32_t& right) const;
  void cbc(const uint8_t iv[8], ByteView data, bool decrypt) const;

 private:
  uint32_t f(uint32_t x) const;
  uint32_t p_[18] = {};
  uint32_t s_[4][256] = {};
};

// OpenVPN's packet id replay protection for one direction: ids start at 1; an id is taken once, if it is newer than any seen or within the
// last kWindow of the newest.
class ReplayWindow {
 public:
  static constexpr uint32_t kWindow = 64;
  // True (and the id is recorded) if `id` was not seen and is not too old.
  [[nodiscard]] bool accept(uint32_t id);
  uint32_t highest() const { return highest_; }

 private:
  uint32_t highest_ = 0;
  uint64_t seen_ = 0;   // bit i: highest_ - i was seen
};

// The data channel keys of one key state (one key_id), both directions.
class DataChannel {
 public:
  // The largest overhead a packet gets: header 4, packet id 4, tag 16 (AEAD); header 4, HMAC 64, IV 16, packet id 4, padding 16 (CBC).
  static constexpr uint32_t kMaxOverhead = 4 + 64 + 16 + 4 + 16;
  // When the packet id gets this high, a new key is due (OpenVPN renegotiates before the 32-bit counter wraps).
  static constexpr uint32_t kRenegotiateAtPacketId = 0xFF000000u;

  ~DataChannel();
  // Keys from key2 for `cipher` (and `digest`, for the CBC ciphers). `client`: this end is the client (sends with key 0).
  [[nodiscard]] bool init(const Key2& keys, Cipher cipher, Digest digest, bool client, crypto::IRandom* random);
  bool ready() const { return ready_; }
  Cipher cipher() const { return cipher_; }
  // The bytes this cipher adds to a payload of `payload` bytes (header excluded).
  uint32_t overhead(uint32_t payload) const;
  // Encrypts `payload` after `header` (P_DATA_V1: the opcode byte; P_DATA_V2: the opcode and peer id, 4 bytes) into `out`: the whole
  // packet. Returns its length; 0 if `out` is too small, the packet id is used up, or the random source failed.
  uint32_t seal(ConstByteView header, ConstByteView payload, ByteView out);
  // Decrypts a packet whose first `header_length` bytes are the header (1 or 4): the payload into `out`, its length in *length. False if
  // it does not authenticate, is malformed, or is a replay.
  [[nodiscard]] bool open(ConstByteView packet, uint32_t header_length, ByteView out, uint32_t* length);
  uint32_t next_packet_id() const { return send_id_; }

 private:
  bool ready_ = false;
  Cipher cipher_ = Cipher::Aes256Gcm;
  Digest digest_ = Digest::Sha1;
  crypto::IRandom* random_ = nullptr;
  uint32_t send_id_ = 1;
  ReplayWindow replay_;
  // AEAD
  crypto::AesGcm gcm_send_, gcm_receive_;
  crypto::ChaCha20Poly1305 chacha_send_, chacha_receive_;
  uint8_t iv_send_[8] = {}, iv_receive_[8] = {};
  // CBC
  crypto::Aes aes_send_, aes_receive_;
  Blowfish bf_send_, bf_receive_;
  uint8_t hmac_send_[kHmacKeyMax] = {}, hmac_receive_[kHmacKeyMax] = {};
};

// How control packets are protected.
enum class TlsWrap : uint8_t { None, TlsAuth, TlsCrypt, TlsCryptV2 };

// The control channel's outer layer: tls-auth (HMAC with a replay-protected packet id and time), tls-crypt and tls-crypt-v2 (encrypted and
// authenticated), or nothing. A control packet is the opcode byte, the 8-byte session id, and the rest (ack block, message packet id,
// payload), which is what wrap() takes and unwrap() gives back.
class ControlWrap {
 public:
  ~ControlWrap();
  // None: no key. TlsAuth: `keys` and `key_direction` (-1 bidirectional, 0, 1) with `digest`. TlsCrypt / TlsCryptV2: `keys` (Kc for v2)
  // and, for v2, `wkc` (appended to P_CONTROL_HARD_RESET_CLIENT_V3). `client`: this end is the client.
  [[nodiscard]] bool init(TlsWrap mode, const Key2* keys, int key_direction, Digest digest, ConstByteView wkc, bool client);
  TlsWrap mode() const { return mode_; }
  // The bytes it adds to a packet.
  uint32_t overhead() const;
  // The whole packet for opcode byte `op` (key id included), session id `sid` and `rest`, appended to *out. `now_seconds` is the time
  // the packet id carries. False if memory ran out.
  [[nodiscard]] bool wrap(uint8_t op, ConstByteView sid, ConstByteView rest, uint32_t now_seconds, ByteBuffer* out);
  // Checks and opens a packet: *op, *sid (8 bytes) and the rest into *rest. False if it does not authenticate, is malformed or a replay
  // (the packet is then dropped, as OpenVPN does: it may be an attacker's).
  [[nodiscard]] bool unwrap(ConstByteView packet, uint8_t* op, uint8_t sid[kSessionIdBytes], ByteBuffer* rest);

 private:
  bool replay_ok(uint32_t id, uint32_t time);
  TlsWrap mode_ = TlsWrap::None;
  Digest digest_ = Digest::Sha1;
  uint8_t hmac_send_[kHmacKeyMax] = {}, hmac_receive_[kHmacKeyMax] = {};
  crypto::Aes ctr_send_, ctr_receive_;
  uint8_t wkc_bytes_[1024] = {};   // tls-crypt-v2's wrapped client key (at most TLS_CRYPT_V2_MAX_WKC_LEN bytes)
  uint32_t wkc_length_ = 0;
  uint32_t send_id_ = 0;
  // the replay window of the long-form packet ids (id, time)
  uint32_t replay_time_ = 0;
  ReplayWindow replay_;
};

}  // namespace network::vpn::openvpn
