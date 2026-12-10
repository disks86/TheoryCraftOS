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

#include "Network/Vpn/OpenVpn/OpenVpnStaticKey.hpp"

namespace network::vpn::openvpn {

using namespace crypto;

namespace {
constexpr uint32_t kPacketIdLongBytes = 8;

void put32(ByteView out, uint32_t v) {
  out[0] = static_cast<uint8_t>(v >> 24);
  out[1] = static_cast<uint8_t>(v >> 16);
  out[2] = static_cast<uint8_t>(v >> 8);
  out[3] = static_cast<uint8_t>(v);
}
uint32_t get32(ConstByteView v) { return static_cast<uint32_t>(v[0]) << 24 | static_cast<uint32_t>(v[1]) << 16 | static_cast<uint32_t>(v[2]) << 8 | v[3]; }
}  // namespace

// ------------------------------------------------------------------------------------------------ packet_id_rec

bool PacketIdReplay::init(uint32_t window, uint32_t seconds) {
  list_.clear();
  window_ = window > kMaxReplayWindow ? kMaxReplayWindow : window;
  seconds_ = seconds > kMaxReplayTime ? kMaxReplayTime : seconds;
  head_ = size_ = id_ = time_ = 0;
  last_reap_ = 0;
  if (window_ && !list_.reserve(window_)) [[unlikely]] return false;
  for (uint32_t i = 0; i < window_; ++i)
    if (!list_.push_back(kUnseen)) [[unlikely]] return false;
  return true;
}

void PacketIdReplay::push(uint64_t value) {
  // CIRC_LIST_PUSH: the head moves back one, the new entry is item(0)
  head_ = (head_ + window_ - 1) % window_;
  list_[head_] = value;
  size_ += size_ < window_;
}

bool PacketIdReplay::test(uint32_t id, uint32_t time) const {
  if (id == 0) return false;
  if (window_) {
    if (time == time_) {
      if (id > id_) return true;
      const uint32_t diff = id_ - id;
      if (diff >= size_) return false;   // "large diff"
      return item(diff) == kUnseen;      // (else "replay")
    }
    return time > time_;   // (time going back is refused; a new series is taken)
  }
  if (time == time_) return id_ == 0 || id == id_ + 1;
  if (time < time_) return false;
  return id == 1;
}

void PacketIdReplay::add(uint32_t id, uint32_t time, uint64_t now) {
  if (!window_) {
    time_ = time;
    id_ = id;
    return;
  }
  if (size_ == 0 || time > time_ || (id >= window_ && id - window_ > id_)) {
    time_ = time;
    id_ = id > window_ ? id - window_ : 0;
    head_ = size_ = 0;   // CIRC_LIST_RESET
  }
  for (; id_ < id; ++id_) push(kUnseen);
  const uint32_t diff = id_ - id;
  if (diff < size_ && now > kExpired) item(diff) = now;
}

void PacketIdReplay::reap_test(uint64_t now) {
  if (last_reap_ + kReapInterval > now) return;
  if (seconds_) {
    bool expire = false;
    for (uint32_t i = 0; i < size_; ++i) {
      const uint64_t t = item(i);
      if (t == kExpired) break;
      if (!expire && t && t + seconds_ < now) expire = true;
      if (expire) item(i) = kExpired;
    }
  }
  last_reap_ = now;
}

bool PacketIdReplay::check(uint32_t id, uint32_t time, uint64_t now) {
  reap_test(now);
  if (!test(id, time)) return false;
  add(id, time, now);
  return true;
}

// ------------------------------------------------------------------------------------------------ the channel

StaticKeyChannel::~StaticKeyChannel() {
  ByteView(hmac_send_).fill(0);
  ByteView(hmac_receive_).fill(0);
}

bool StaticKeyChannel::init(const Key2& keys, const StaticKeyConfig& config, IRandom* random) {
  ready_ = false;
  if (config.encrypt && (cipher_is_aead(config.cipher) || !random)) [[unlikely]] return false;
  config_ = config;
  random_ = random;
  send_id_ = 0;
  send_time_ = 0;
  // key_direction_state_init(): bidirectional out 0 / in 0; normal (0) out 0 / in 1; inverse (1) out 1 / in 0
  const uint32_t out_key = config.key_direction == 1 ? 1 : 0;
  const uint32_t in_key = config.key_direction == 0 ? 1 : 0;
  if (config.encrypt) {
    const uint32_t key_bytes = cipher_key_bytes(config.cipher);
    const ConstByteView ks = keys.cipher(out_key).first(key_bytes), kr = keys.cipher(in_key).first(key_bytes);
    const bool ok = config.cipher == Cipher::BfCbc ? bf_send_.set_key(ks) && bf_receive_.set_key(kr) : aes_send_.set_key(ks) && aes_receive_.set_key(kr);
    if (!ok) [[unlikely]] return false;
  }
  const uint32_t mac = digest_bytes(config.digest);
  ByteView(hmac_send_).first(mac).copy_from(keys.hmac(out_key).first(mac));
  ByteView(hmac_receive_).first(mac).copy_from(keys.hmac(in_key).first(mac));
  if (!replay_.init(config.replay_window, config.replay_seconds)) [[unlikely]] return false;
  ready_ = true;
  return true;
}

uint32_t StaticKeyChannel::overhead(uint32_t payload) const {
  const uint32_t pid = config_.packet_ids ? kPacketIdLongBytes : 0, mac = digest_bytes(config_.digest);
  if (!config_.encrypt) return mac + pid;
  const uint32_t block = cipher_block_bytes(config_.cipher);
  const uint32_t padded = (pid + payload) / block * block + block;
  return mac + block + padded - payload;
}

uint32_t StaticKeyChannel::seal(ConstByteView payload, uint32_t now, ByteView out) {
  if (!ready_) [[unlikely]] return 0;
  const uint64_t total = payload.size() + overhead(static_cast<uint32_t>(payload.size()));
  if (total > out.size()) [[unlikely]] return 0;
  const uint32_t mac = digest_bytes(config_.digest);
  const uint32_t pid = config_.packet_ids ? kPacketIdLongBytes : 0;
  uint32_t id = 0, time = 0;
  if (pid) {
    // packet_id_send_update() in long form: the series' time is when it started; after id 0xFFFFFFFF a new series, once time moved on
    uint32_t next_time = send_time_ ? send_time_ : now;
    uint32_t next_id = send_id_;
    if (next_id == 0xFFFFFFFFu) {
      if (now <= next_time) [[unlikely]] return 0;   // "packet ID roll over"
      next_time = now;
      next_id = 0;
    }
    id = next_id + 1;
    time = next_time;
  }
  ByteView body = out.subview(mac, total - mac);   // what the HMAC covers
  if (config_.encrypt) {
    const uint32_t block = cipher_block_bytes(config_.cipher);
    const uint32_t plain = pid + static_cast<uint32_t>(payload.size());
    const uint32_t padded = plain / block * block + block;
    if (!random_->fill(body.first(block))) [[unlikely]] return 0;
    ByteView ct = body.subview(block, padded);
    if (pid) {
      put32(ct, id);
      put32(ct.subview(4), time);
    }
    ct.subview(pid, payload.size()).copy_from(payload);
    ct.subview(plain).fill(static_cast<uint8_t>(padded - plain));
    uint8_t iv[16];
    ByteView(iv).first(block).copy_from(body.first(block));
    if (config_.cipher == Cipher::BfCbc) bf_send_.cbc(iv, ct, false);
    else aes_send_.cbc(iv, ct, false);
  } else {
    if (pid) {
      put32(body, id);
      put32(body.subview(4), time);
    }
    body.subview(pid, payload.size()).copy_from(payload);
  }
  if (mac) {
    uint8_t m[kMaxHashSize];
    hmac(digest_hash(config_.digest), ConstByteView(hmac_send_, mac), body, m);
    out.first(mac).copy_from(ConstByteView(m, mac));
  }
  if (pid) {
    send_id_ = id;
    send_time_ = time;
  }
  return static_cast<uint32_t>(total);
}

bool StaticKeyChannel::open(ConstByteView packet, uint64_t now, ByteView out, uint32_t* length) {
  if (!ready_) [[unlikely]] return false;
  const uint32_t mac = digest_bytes(config_.digest);
  const uint32_t pid = config_.packet_ids ? kPacketIdLongBytes : 0;
  if (packet.size() < mac) [[unlikely]] return false;   // "missing authentication info"
  const ConstByteView body = packet.subview(mac);
  if (mac) {
    uint8_t m[kMaxHashSize];
    hmac(digest_hash(config_.digest), ConstByteView(hmac_receive_, mac), body, m);
    if (!equal_constant_time(m, packet.data(), mac)) [[unlikely]] return false;   // "packet HMAC authentication failed"
  }
  ConstByteView plain;
  if (config_.encrypt) {
    const uint32_t block = cipher_block_bytes(config_.cipher);
    if (body.size() < block + 1) [[unlikely]] return false;   // "missing IV info" / "missing payload"
    const ConstByteView ct = body.subview(block);
    if (ct.size() % block || ct.size() > out.size()) [[unlikely]] return false;   // ("cipher final failed": not whole blocks)
    uint8_t iv[16];
    ByteView(iv).first(block).copy_from(body.first(block));
    ByteView data = out.first(ct.size());
    data.copy_from(ct);
    if (config_.cipher == Cipher::BfCbc) bf_receive_.cbc(iv, data, true);
    else aes_receive_.cbc(iv, data, true);
    // PKCS#7, as EVP_DecryptFinal checks it
    const uint8_t pad = data[data.size() - 1];
    if (pad == 0 || pad > block) [[unlikely]] return false;
    uint8_t bad = 0;
    for (uint32_t i = 0; i < pad; ++i) bad |= data[data.size() - 1 - i] ^ pad;
    if (bad) [[unlikely]] return false;
    plain = ConstByteView(data).first(data.size() - pad);
  } else {
    if (body.size() > out.size()) [[unlikely]] return false;
    out.first(body.size()).copy_from(body);
    plain = ConstByteView(out).first(body.size());
  }
  if (plain.size() < pid) [[unlikely]] return false;   // "error reading packet-id"
  if (pid) {
    const uint32_t id = get32(plain), time = get32(plain.subview(4));
    if (!replay_.check(id, time, now)) [[unlikely]] return false;
  }
  const uint64_t n = plain.size() - pid;
  for (uint64_t i = 0; i < n; ++i) out[i] = out[i + pid];   // (the payload to the front: it follows the packet id)
  *length = static_cast<uint32_t>(n);
  return true;
}

}  // namespace network::vpn::openvpn
