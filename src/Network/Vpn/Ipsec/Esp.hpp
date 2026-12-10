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

// One direction of an ESP security association (RFC 4303): sealing payloads into ESP packets with a sequence number, or opening them with
// the anti-replay window, extended sequence numbers included (RFC 4303 appendix A). The ciphers are those of IpsecCrypto.hpp: CBC with
// a separate HMAC (RFC 3602, RFC 2451, RFC 2404, RFC 4868), AES-GCM with a 16-byte ICV (RFC 4106) and ChaCha20-Poly1305 (RFC 7634). The
// payload is whatever the mode puts there: a whole inner IP packet in tunnel mode (next header 4 or 41), a UDP datagram with its header
// in transport mode (next header 17). Packets are plain ESP; the caller wraps them in UDP for NAT traversal (RFC 3948).
//
//   packet: SPI(4) | sequence(4) | IV | encrypted { payload | padding | pad length | next header } | ICV
#pragma once
#include "Network/Vpn/Ipsec/IpsecCrypto.hpp"

namespace network::vpn::ipsec {

constexpr uint8_t kNextHeaderIpv4 = 4, kNextHeaderIpv6 = 41, kNextHeaderUdp = 17, kNextHeaderNone = 59, kNextHeaderIpcomp = 108;
constexpr uint32_t kMaxReplayWindow = 1024;

class EspSa {
 public:
  enum class Opened : uint8_t { Ok, Malformed, Replayed, BadIcv };

  // Keys this direction: `encryption_key` is encryption_key_bytes() long (an AEAD's salt at its end), `integrity_key`
  // integrity_key_bytes() long (empty for an AEAD). `replay_window` (inbound: 0 turns the check off, else 32..1024 packets).
  [[nodiscard]] bool init(const Suite& suite, uint32_t spi, ConstByteView encryption_key, ConstByteView integrity_key, uint32_t replay_window);
  void wipe();
  bool ready() const { return ready_; }
  uint32_t spi() const { return spi_; }
  const Suite& suite() const { return suite_; }

  // ---- outbound
  // The most bytes ESP adds around a payload (header, IV, padding, trailer, ICV).
  uint32_t max_overhead() const;
  // Seals `payload` (with `next_header`) into `out`; its length in *length. False if it does not fit, or the sequence numbers are used
  // up (2^32 - 1 without ESN: the SA must be replaced before).
  [[nodiscard]] bool seal(uint8_t next_header, ConstByteView payload, ByteView out, uint32_t* length);
  uint64_t sent() const { return sent_; }
  bool exhausted() const { return suite_.esn ? sent_ == ~0ull : sent_ >= 0xFFFFFFFFull; }

  // ---- inbound
  // Opens a packet (decrypted in place): checks the ICV, the sequence number against the window, the padding. On Ok *payload is the
  // payload inside `packet` and *next_header what it is.
  Opened open(ByteView packet, uint8_t* next_header, ConstByteView* payload);
  uint64_t received() const { return received_; }
  // The SPI of an ESP packet (0 if it is too short to have one).
  static uint32_t spi_of(ConstByteView packet);

 private:
  bool replay_ok(uint64_t sequence) const;
  void replay_update(uint64_t sequence);
  uint64_t full_sequence(uint32_t low) const;
  uint32_t align() const;

  bool ready_ = false;
  Suite suite_;
  uint32_t spi_ = 0;
  Cipher cipher_;
  Mac mac_;
  uint64_t sent_ = 0, received_ = 0;
  uint32_t window_ = 0;
  uint64_t top_ = 0;   // the highest authenticated sequence number seen
  uint64_t bitmap_[kMaxReplayWindow / 64] = {};   // bit i: top_ - i was seen
};

}  // namespace network::vpn::ipsec
