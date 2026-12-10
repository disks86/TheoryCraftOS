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

// OpenVPN's static key mode (--secret, OpenVPN 2.6's crypto.c openvpn_encrypt_v1 / openvpn_decrypt_v1 and packet_id.c): one pre-shared
// key2, no TLS, no opcode byte. A packet is
//   CBC cipher:   [HMAC(IV | ciphertext)] [IV] [E(packet id | payload | PKCS#7 padding)]
//   cipher none:  [HMAC(packet id | payload)] [packet id] [payload]
// with the long-form packet id (a 32-bit id, then the 32-bit time the sender started counting, both big-endian), left out with no-replay.
// The key direction picks the halves: none (bidirectional) sends and receives with key 0; 0 sends with key 0 and receives with key 1; 1
// the other way round. AEAD ciphers are not spoken in static key mode (OpenVPN refuses them there too).
#pragma once
#include "ObjectContainer/List.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnCrypto.hpp"

namespace network::vpn::openvpn {

constexpr uint32_t kDefaultReplayWindow = 64, kMaxReplayWindow = 65536;   // DEFAULT_SEQ_BACKTRACK, MAX_SEQ_BACKTRACK
constexpr uint32_t kDefaultReplayTime = 15, kMaxReplayTime = 600;        // DEFAULT_TIME_BACKTRACK, MAX_TIME_BACKTRACK

// packet_id_rec: the replay protection of long-form packet ids, OpenVPN 2.6's rules exactly. With a window (seq_backtrack > 0, UDP's
// replay-window n t): ids of the current time may come in any order within n of the newest, each once, and are forgotten t seconds after
// they came; a newer time starts a new series; an older one is refused. With no window (0): every series starts at 1 and goes up by one.
class PacketIdReplay {
 public:
  explicit PacketIdReplay(allocators::IAllocator& allocator) : list_(allocator) {}
  // False if memory ran out. `window` up to kMaxReplayWindow, `seconds` up to kMaxReplayTime.
  [[nodiscard]] bool init(uint32_t window, uint32_t seconds);
  // packet_id_test(): whether a packet with this id and time may be taken.
  bool test(uint32_t id, uint32_t time) const;
  // packet_id_add(): records it (after the packet authenticated and test() said yes). `now` in seconds.
  void add(uint32_t id, uint32_t time, uint64_t now);
  // packet_id_reap_test(): every 5 seconds, forgets ids older than the time window.
  void reap_test(uint64_t now);
  // test(), then add() if it passed: what crypto_check_replay() does.
  [[nodiscard]] bool check(uint32_t id, uint32_t time, uint64_t now);

 private:
  static constexpr uint64_t kUnseen = 0, kExpired = 1, kReapInterval = 5;
  uint64_t& item(uint32_t index) { return list_[(head_ + index) % window_]; }
  uint64_t item(uint32_t index) const { return list_[(head_ + index) % window_]; }
  void push(uint64_t value);

  List<uint64_t> list_;   // the circular seq_list: item(0) is the newest id's entry (when it came; 0 unseen; 1 expired)
  uint32_t window_ = 0, seconds_ = 0;
  uint32_t head_ = 0, size_ = 0;
  uint32_t id_ = 0, time_ = 0;   // the newest id seen and its series' time
  uint64_t last_reap_ = 0;
};

struct StaticKeyConfig {
  bool encrypt = true;              // false: cipher none
  Cipher cipher = Cipher::BfCbc;    // a CBC cipher (with encrypt)
  Digest digest = Digest::Sha1;     // none: no HMAC
  int key_direction = -1;           // -1 bidirectional, 0, 1
  bool packet_ids = true;           // false: no-replay
  uint32_t replay_window = kDefaultReplayWindow, replay_seconds = kDefaultReplayTime;
};

class StaticKeyChannel {
 public:
  explicit StaticKeyChannel(allocators::IAllocator& allocator) : replay_(allocator) {}
  ~StaticKeyChannel();
  // False for an AEAD cipher, a missing random source, or memory that ran out.
  [[nodiscard]] bool init(const Key2& keys, const StaticKeyConfig& config, crypto::IRandom* random);
  bool ready() const { return ready_; }
  // The bytes a payload of `payload` bytes grows by.
  uint32_t overhead(uint32_t payload) const;
  // The largest overhead of any packet (for buffers).
  static constexpr uint32_t kMaxOverhead = 64 + 16 + 8 + 16;
  // Seals `payload` into `out`; the packet's length, 0 if `out` is too small or the packet ids are used up. `now` is the time in seconds
  // a new series of packet ids starts with (wall-clock time, as OpenVPN sends it).
  uint32_t seal(ConstByteView payload, uint32_t now, ByteView out);
  // Opens a packet into `out`, its length in *length. False if it does not authenticate, is malformed or a replay. `now`: seconds (any
  // monotonic count) for the replay window's time limit.
  [[nodiscard]] bool open(ConstByteView packet, uint64_t now, ByteView out, uint32_t* length);
  uint32_t send_id() const { return send_id_; }

 private:
  bool ready_ = false;
  StaticKeyConfig config_;
  crypto::IRandom* random_ = nullptr;
  uint32_t send_id_ = 0, send_time_ = 0;
  PacketIdReplay replay_;
  crypto::Aes aes_send_, aes_receive_;
  Blowfish bf_send_, bf_receive_;
  uint8_t hmac_send_[kHmacKeyMax] = {}, hmac_receive_[kHmacKeyMax] = {};
};

}  // namespace network::vpn::openvpn
