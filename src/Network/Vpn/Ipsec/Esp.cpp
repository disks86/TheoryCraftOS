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

#include "Network/Vpn/Ipsec/Esp.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::ipsec {

namespace {
void put32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 24);
  p[1] = static_cast<uint8_t>(v >> 16);
  p[2] = static_cast<uint8_t>(v >> 8);
  p[3] = static_cast<uint8_t>(v);
}
uint32_t get32(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }
}  // namespace

bool EspSa::init(const Suite& suite, uint32_t spi, ConstByteView encryption_key, ConstByteView integrity_key, uint32_t replay_window) {
  wipe();
  suite_ = suite;
  spi_ = spi;
  if (!cipher_.set_key(suite.encryption, suite.key_bits, encryption_key)) [[unlikely]] return false;
  if (!is_aead(suite.encryption) && !mac_.set_key(suite.integrity, integrity_key)) [[unlikely]] {
    wipe();
    return false;
  }
  window_ = replay_window == 0 ? 0 : replay_window < 32 ? 32 : replay_window > kMaxReplayWindow ? kMaxReplayWindow : replay_window;
  ready_ = true;
  return true;
}

void EspSa::wipe() {
  cipher_.wipe();
  mac_.wipe();
  ready_ = false;
  sent_ = received_ = top_ = 0;
  for (uint64_t& w : bitmap_) w = 0;
}

uint32_t EspSa::align() const {
  const uint32_t block = cipher_.block_bytes();
  return block > 4 ? block : 4;
}

uint32_t EspSa::max_overhead() const {
  const uint32_t icv = cipher_.aead() ? cipher_.icv_bytes() : mac_.icv_bytes();
  return 8 + cipher_.iv_bytes() + 2 + (align() - 1) + icv;
}

uint32_t EspSa::spi_of(ConstByteView packet) { return packet.size() < 8 ? 0 : get32(packet.data()); }

bool EspSa::seal(uint8_t next_header, ConstByteView payload, ByteView out, uint32_t* length) {
  if (!ready_ || exhausted()) [[unlikely]] return false;
  const uint32_t a = align(), iv = cipher_.iv_bytes(), icv = cipher_.aead() ? cipher_.icv_bytes() : mac_.icv_bytes();
  if (payload.size() > 65535) [[unlikely]] return false;
  const uint32_t plain = static_cast<uint32_t>(payload.size()) + 2;
  const uint32_t padding = (a - plain % a) % a;
  const uint32_t encrypted = plain + padding;
  const uint64_t total = uint64_t{8} + iv + encrypted + icv;
  if (total > out.size()) [[unlikely]] return false;
  const uint64_t sequence = ++sent_;
  uint8_t* p = out.data();
  put32(p, spi_);
  put32(p + 4, static_cast<uint32_t>(sequence));
  ByteView body = out.subview(8 + iv, encrypted);
  body.first(payload.size()).copy_from(payload);
  for (uint32_t i = 0; i < padding; ++i) body[payload.size() + i] = static_cast<uint8_t>(i + 1);   // RFC 4303 2.4: 1, 2, 3, ...
  body[encrypted - 2] = static_cast<uint8_t>(padding);
  body[encrypted - 1] = next_header;
  uint8_t high[4];
  put32(high, static_cast<uint32_t>(sequence >> 32));
  if (cipher_.aead()) {
    // RFC 4106 3.1 / RFC 7634 2: the IV is the 64-bit sequence number (unique for the key); the AAD is SPI | [high 32 bits] | low 32 bits.
    uint8_t ivb[8];
    put32(ivb, static_cast<uint32_t>(sequence >> 32));
    put32(ivb + 4, static_cast<uint32_t>(sequence));
    out.subview(8, 8).copy_from(ConstByteView(ivb));
    uint8_t aad[12];
    put32(aad, spi_);
    uint32_t aad_bytes = 8;
    if (suite_.esn) {
      put32(aad + 4, static_cast<uint32_t>(sequence >> 32));
      put32(aad + 8, static_cast<uint32_t>(sequence));
      aad_bytes = 12;
    } else {
      put32(aad + 4, static_cast<uint32_t>(sequence));
    }
    cipher_.seal(ivb, ConstByteView(aad, aad_bytes), body, out.subview(8 + iv + encrypted, icv));
  } else {
    // CBC: an IV nobody can predict that needs no random source per packet - the cipher applied to a block made of the SPI and the
    // sequence number (NIST SP 800-38A appendix C, the first method), never repeated under this key.
    // (The sequence number leads, so that 3DES's 8-byte block holds all of it.)
    uint8_t counter[16] = {};
    put32(counter, static_cast<uint32_t>(sequence >> 32));
    put32(counter + 4, static_cast<uint32_t>(sequence));
    put32(counter + 8, spi_);
    const uint8_t zero[16] = {};
    ByteView ivv = out.subview(8, iv);
    ivv.copy_from(ConstByteView(counter, iv));
    cipher_.cbc(zero, ivv, false);   // one block encrypted: E(counter)
    cipher_.cbc(ivv.data(), body, false);
    mac_.compute(out.first(8 + iv + encrypted), suite_.esn ? ConstByteView(high) : ConstByteView(), out.subview(8 + iv + encrypted, icv).data());
  }
  *length = static_cast<uint32_t>(total);
  return true;
}

uint64_t EspSa::full_sequence(uint32_t low) const {
  if (!suite_.esn) return low;
  // RFC 4303 appendix A2.2: the high half that places `low` nearest the window.
  const uint32_t w = window_ ? window_ : 32;
  const uint32_t tl = static_cast<uint32_t>(top_), th = static_cast<uint32_t>(top_ >> 32);
  uint32_t high;
  if (tl >= w - 1) high = low >= tl - w + 1 ? th : th + 1;
  else high = low >= static_cast<uint32_t>(tl - w + 1) ? th - 1 : th;
  return (uint64_t{high} << 32) | low;
}

bool EspSa::replay_ok(uint64_t sequence) const {
  if (sequence == 0 && !suite_.esn) return false;
  if (window_ == 0) return true;
  if (sequence > top_) return true;
  const uint64_t back = top_ - sequence;
  if (back >= window_) return false;
  return ((bitmap_[back / 64] >> (back % 64)) & 1) == 0;
}

void EspSa::replay_update(uint64_t sequence) {
  if (window_ == 0) {
    if (sequence > top_) top_ = sequence;
    return;
  }
  constexpr uint32_t kWords = kMaxReplayWindow / 64;
  if (sequence > top_) {
    const uint64_t shift = sequence - top_;
    if (shift >= kMaxReplayWindow) {
      for (uint64_t& w : bitmap_) w = 0;
    } else {
      // bit i moves to bit i + shift
      const uint32_t words = static_cast<uint32_t>(shift / 64), bits = static_cast<uint32_t>(shift % 64);
      for (uint32_t i = kWords; i-- > 0;) {
        uint64_t v = 0;
        if (i >= words) {
          v = bitmap_[i - words] << bits;
          if (bits && i >= words + 1) v |= bitmap_[i - words - 1] >> (64 - bits);
        }
        bitmap_[i] = v;
      }
    }
    top_ = sequence;
    bitmap_[0] |= 1;
    return;
  }
  const uint64_t back = top_ - sequence;
  if (back < kMaxReplayWindow) bitmap_[back / 64] |= uint64_t{1} << (back % 64);
}

EspSa::Opened EspSa::open(ByteView packet, uint8_t* next_header, ConstByteView* payload) {
  if (!ready_) [[unlikely]] return Opened::Malformed;
  const uint32_t iv = cipher_.iv_bytes(), icv = cipher_.aead() ? cipher_.icv_bytes() : mac_.icv_bytes();
  if (packet.size() < uint64_t{8} + iv + 4 + icv) [[unlikely]] return Opened::Malformed;
  const uint64_t encrypted = packet.size() - 8 - iv - icv;
  if (encrypted % align() != 0 && !cipher_.aead()) [[unlikely]] return Opened::Malformed;
  if (get32(packet.data()) != spi_) [[unlikely]] return Opened::Malformed;
  const uint64_t sequence = full_sequence(get32(packet.data() + 4));
  if (!replay_ok(sequence)) return Opened::Replayed;
  ByteView body = packet.subview(8 + iv, encrypted);
  uint8_t high[4];
  put32(high, static_cast<uint32_t>(sequence >> 32));
  if (cipher_.aead()) {
    uint8_t aad[12];
    put32(aad, spi_);
    uint32_t aad_bytes = 8;
    if (suite_.esn) {
      put32(aad + 4, static_cast<uint32_t>(sequence >> 32));
      put32(aad + 8, static_cast<uint32_t>(sequence));
      aad_bytes = 12;
    } else {
      put32(aad + 4, static_cast<uint32_t>(sequence));
    }
    if (!cipher_.open(packet.subview(8, 8).data(), ConstByteView(aad, aad_bytes), body, packet.subview(8 + iv + encrypted, icv))) [[unlikely]]
      return Opened::BadIcv;
  } else {
    if (!mac_.verify(packet.first(8 + iv + encrypted), suite_.esn ? ConstByteView(high) : ConstByteView(), packet.subview(8 + iv + encrypted, icv))) [[unlikely]]
      return Opened::BadIcv;
    cipher_.cbc(packet.subview(8, iv).data(), body, true);
  }
  const uint8_t pad = body[encrypted - 2];
  if (pad + uint64_t{2} > encrypted) [[unlikely]] return Opened::Malformed;
  const uint64_t data_bytes = encrypted - 2 - pad;
  for (uint32_t i = 0; i < pad; ++i)
    if (body[data_bytes + i] != static_cast<uint8_t>(i + 1)) [[unlikely]] return Opened::Malformed;
  replay_update(sequence);
  ++received_;
  *next_header = body[encrypted - 1];
  *payload = ConstByteView(body.first(data_bytes));
  return Opened::Ok;
}

}  // namespace network::vpn::ipsec
