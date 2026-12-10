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

// MPPE, Microsoft Point-to-Point Encryption (RFC 3078, keys of RFC 3079): RC4 over each PPP frame, its key changed for every frame
// (stateless, "historyless") or every 256 frames (stateful), with a 12-bit coherency count that lets the receiver follow. One direction
// of one link per object. The key changes and the receiver's handling of lost and late frames follow what Windows and Linux do (the
// RFC's text differs from them in places: Linux's ppp_mppe.c documents where), so that the two ends stay in step.
#pragma once
#include <stdint.h>
#include "Crypto/Rc4.hpp"
#include "Utility/ArrayView.hpp"

namespace network::vpn::ppp {

// The bits of CCP option 18 (MPPE/MPPC, RFC 3078 2.1), as a 32-bit value in network order.
constexpr uint32_t kMppeStateless = 0x01000000u;   // H: a new key for every packet
constexpr uint32_t kMppe56 = 0x00000080u;          // M: 56-bit keys
constexpr uint32_t kMppe128 = 0x00000040u;         // S: 128-bit keys
constexpr uint32_t kMppe40 = 0x00000020u;          // L: 40-bit keys
constexpr uint32_t kMppeObsolete = 0x00000010u;    // D: obsolete
constexpr uint32_t kMppc = 0x00000001u;            // C: MPPC compression (RFC 2118, Media/Mppc.hpp), with MPPE in one header
constexpr uint32_t kMppeKeyBits = kMppe40 | kMppe56 | kMppe128;

// The MPPE header's flag bits (first byte) and the coherency count's range.
constexpr uint8_t kMppeFlushed = 0x80, kMppeEncrypted = 0x10;
constexpr uint16_t kMppeCountSpace = 0x1000;
constexpr uint32_t kMppeOverhead = 4;   // the 0x00FD protocol field and the 2-byte header, beyond the frame it carries

class MppeDirection {
 public:
  enum class Result : uint8_t {
    Ok,         // decrypted
    Lost,       // stateful: a frame was lost; the receiver discards until a flushed frame comes (send a CCP Reset-Request)
    Dropped,    // a late or malformed frame, dropped
    Fatal,      // too many bad frames: the link is under attack or broken
  };

  MppeDirection() = default;
  ~MppeDirection() { wipe(); }
  MppeDirection(const MppeDirection&) = delete;
  MppeDirection& operator=(const MppeDirection&) = delete;

  // Starts with the start key (RFC 3079 3.3/3.4 GetAsymmetricStartKey: 8 bytes for 40- and 56-bit keys, 16 for 128), `key_bit` one of
  // kMppe40/56/128, stateless or stateful. False for a key of the wrong length.
  [[nodiscard]] bool start(ConstByteView start_key, uint32_t key_bit, bool stateful);
  bool started() const { return started_; }

  // Sender. Encrypts the frame `protocol` + `payload` into `out`: the 2-byte MPPE header then the encrypted protocol (2 bytes) and payload.
  // Returns the length written, 0 if `out` is too small or not started.
  [[nodiscard]] uint32_t encrypt(uint16_t protocol, ConstByteView payload, ByteView out);
  // A CCP Reset-Request came: the next frame sent is flushed (sent under a new key, with the A bit).
  void reset_requested() { flush_pending_ = true; }

  // Receiver. `body` is the MPPE header and the encrypted data (what followed the 0x00FD protocol field). On Ok, `*protocol` is the
  // inner frame's protocol and `out` holds its payload (`*length` bytes).
  [[nodiscard]] Result decrypt(ConstByteView body, uint16_t* protocol, ByteView out, uint32_t* length);
  bool discarding() const { return discard_; }

  // With MPPC, which shares the header (RFC 3078 3: A flushes both the key and the history): the sender's frame in two steps.
  // begin_frame() moves to the next count and, if the frame is flushed - always when stateless, every 256th when stateful, after a
  // Reset-Request, or when `flush` says the compressor needs it - changes the key; it writes the header with A and D (the caller adds
  // MPPC's B and C) and says whether the frame is flushed, so the compressor empties its history too. seal() then encrypts the frame's
  // data in place.
  bool begin_frame(bool flush, uint8_t (&header)[2]);
  void seal(ByteView data) { rc4_.apply(data); }
  // The receiver's side: the header and count checked as decrypt() does, then everything after the header decrypted into `out`
  // (`*length` bytes) for the decompressor; the header's flags are body[0].
  [[nodiscard]] Result open(ConstByteView body, ByteView out, uint32_t* length);

  uint64_t rekeys() const { return rekeys_; }
  void wipe();

 private:
  void rekey(bool initial);
  Result accept(ConstByteView body);

  crypto::Rc4 rc4_;
  uint8_t master_[16] = {}, session_[16] = {};
  uint32_t key_length_ = 0;       // 8 or 16
  uint32_t key_bit_ = 0;
  bool stateful_ = false, started_ = false;
  bool flush_pending_ = false, discard_ = false;
  uint16_t count_ = kMppeCountSpace - 1;
  uint32_t sanity_errors_ = 0;
  uint64_t rekeys_ = 0;
};

}  // namespace network::vpn::ppp
