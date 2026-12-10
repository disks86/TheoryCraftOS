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

#include "Network/Vpn/Ppp/Mppe.hpp"
#include "Crypto/Crypto.hpp"

namespace network::vpn::ppp {

namespace {

constexpr uint8_t kShaPad1[40] = {};
constexpr uint8_t kShaPad2[40] = {0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2,
                                  0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2, 0xF2};
constexpr uint32_t kSanityMax = 1600;

void wipe_bytes(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

}  // namespace

bool MppeDirection::start(ConstByteView start_key, uint32_t key_bit, bool stateful) {
  wipe();
  const uint32_t want = key_bit == kMppe128 ? 16 : 8;
  if ((key_bit != kMppe40 && key_bit != kMppe56 && key_bit != kMppe128) || start_key.size() != want) [[unlikely]] return false;
  key_length_ = want;
  key_bit_ = key_bit;
  stateful_ = stateful;
  ByteView(master_).first(want).copy_from(start_key);
  ByteView(session_).first(want).copy_from(start_key);
  rekey(true);   // GetNewKeyFromSHA once: the initial session key (RFC 3079 3.1 / 7.3, as Windows and Linux do it)
  count_ = kMppeCountSpace - 1;   // so that the first frame counts 0
  flush_pending_ = discard_ = false;
  sanity_errors_ = 0;
  rekeys_ = 0;
  started_ = true;
  return true;
}

// GetNewKeyFromSHA then, except for the initial key, the RC4 step of RFC 3078 7.3; then the salt of shorter keys (RFC 3079 3.1).
void MppeDirection::rekey(bool initial) {
  uint8_t digest[20];
  crypto::Hasher sha(crypto::HashKind::Sha1);
  sha.update(ConstByteView(master_, key_length_));
  sha.update(ConstByteView(kShaPad1));
  sha.update(ConstByteView(session_, key_length_));
  sha.update(ConstByteView(kShaPad2));
  sha.finish(digest);
  const ByteView session = ByteView(session_).first(key_length_);
  session.copy_from(ConstByteView(digest, key_length_));
  if (!initial) {
    crypto::Rc4 interim;
    (void)interim.set_key(ConstByteView(digest, key_length_));
    interim.apply(session);
    ++rekeys_;
  }
  if (key_bit_ == kMppe40) {
    session_[0] = 0xD1;
    session_[1] = 0x26;
    session_[2] = 0x9E;
  } else if (key_bit_ == kMppe56) {
    session_[0] = 0xD1;
  }
  (void)rc4_.set_key(ConstByteView(session_, key_length_));
  wipe_bytes(ByteView(digest));
}

uint32_t MppeDirection::encrypt(uint16_t protocol, ConstByteView payload, ByteView out) {
  if (!started_ || payload.size() > out.size() || out.size() - payload.size() < 4) [[unlikely]] return 0;
  count_ = static_cast<uint16_t>((count_ + 1) % kMppeCountSpace);
  uint8_t flags = kMppeEncrypted;
  if (!stateful_ || (count_ & 0xFF) == 0xFF || flush_pending_) {
    rekey(false);
    flags |= kMppeFlushed;
    flush_pending_ = false;
  }
  out[0] = static_cast<uint8_t>(flags | (count_ >> 8));
  out[1] = static_cast<uint8_t>(count_);
  out[2] = static_cast<uint8_t>(protocol >> 8);
  out[3] = static_cast<uint8_t>(protocol);
  const ByteView body = out.subview(4, payload.size());
  body.copy_from(payload);
  rc4_.apply(out.subview(2, payload.size() + 2));
  return static_cast<uint32_t>(payload.size() + 4);
}

// The header's checks and the count: the key stepped to the frame's, or why the frame is not taken.
MppeDirection::Result MppeDirection::accept(ConstByteView body) {
  const uint8_t flags = body[0];
  const bool flushed = (flags & kMppeFlushed) != 0;
  const uint16_t count = static_cast<uint16_t>(((body[0] & 0x0F) << 8) | body[1]);
  uint32_t penalty = 0;
  if (!(flags & kMppeEncrypted)) [[unlikely]] penalty = 100;
  else if (!stateful_ && !flushed) [[unlikely]] penalty = 100;
  else if (stateful_ && (count & 0xFF) == 0xFF && !flushed) [[unlikely]] penalty = 100;
  if (penalty) [[unlikely]] {
    sanity_errors_ += penalty;
    return sanity_errors_ >= kSanityMax ? Result::Fatal : Result::Dropped;
  }
  if (!stateful_) {
    const uint16_t ahead = static_cast<uint16_t>((count - count_) & (kMppeCountSpace - 1));
    if (ahead == 0 || ahead > kMppeCountSpace / 2) {   // a late frame or a repeat of the last one: its key is gone
      ++sanity_errors_;
      return sanity_errors_ >= kSanityMax ? Result::Fatal : Result::Dropped;
    }
    while (count_ != count) {
      rekey(false);
      count_ = static_cast<uint16_t>((count_ + 1) % kMppeCountSpace);
    }
  } else {
    if (!discard_) {
      count_ = static_cast<uint16_t>((count_ + 1) % kMppeCountSpace);
      // A frame was lost: the key stream is out of step until the sender flushes. If this frame is itself flushed (with MPPC, the one
      // after a packet that did not compress is), it brings the key back at once; Linux would drop it and wait for the next flushed
      // one, by which time the sender has changed its key once more than the receiver can count.
      if (count != count_ && !flushed) {
        discard_ = true;
        return Result::Lost;
      }
      if (count != count_) discard_ = true;
    }
    if (discard_) {
      if (!flushed) return Result::Lost;
      while ((count & ~0xFF) != (count_ & ~0xFF)) {   // a new key for every "flag" frame missed
        rekey(false);
        count_ = static_cast<uint16_t>((count_ + 256) % kMppeCountSpace);
      }
      discard_ = false;
      count_ = count;
    }
    if (flushed) rekey(false);
  }
  return Result::Ok;
}

bool MppeDirection::begin_frame(bool flush, uint8_t (&header)[2]) {
  count_ = static_cast<uint16_t>((count_ + 1) % kMppeCountSpace);
  uint8_t flags = kMppeEncrypted;
  const bool flushed = !stateful_ || (count_ & 0xFF) == 0xFF || flush_pending_ || flush;
  if (flushed) {
    rekey(false);
    flags |= kMppeFlushed;
    flush_pending_ = false;
  }
  header[0] = static_cast<uint8_t>(flags | (count_ >> 8));
  header[1] = static_cast<uint8_t>(count_);
  return flushed;
}

MppeDirection::Result MppeDirection::open(ConstByteView body, ByteView out, uint32_t* length) {
  *length = 0;
  if (!started_ || body.size() < 3) [[unlikely]] return Result::Dropped;
  const Result r = accept(body);
  if (r != Result::Ok) return r;
  const ConstByteView data = body.dropped(2);
  if (data.size() > out.size()) [[unlikely]] return Result::Dropped;
  const ByteView plain = out.first(data.size());
  plain.copy_from(data);
  rc4_.apply(plain);
  *length = static_cast<uint32_t>(data.size());
  sanity_errors_ >>= 1;
  return Result::Ok;
}

MppeDirection::Result MppeDirection::decrypt(ConstByteView body, uint16_t* protocol, ByteView out, uint32_t* length) {
  *length = 0;
  if (!started_ || body.size() < 3) [[unlikely]] return Result::Dropped;
  const Result r = accept(body);
  if (r != Result::Ok) return r;
  // The protocol field: two bytes, or one if the sender compressed it (PFC).
  const ConstByteView data = body.dropped(2);
  uint8_t first = data[0];
  rc4_.apply(ByteView(&first, 1));
  uint32_t taken = 1;
  uint16_t proto = first;
  if (!(first & 0x01)) {
    if (data.size() < 2) [[unlikely]] return Result::Dropped;
    uint8_t second = data[1];
    rc4_.apply(ByteView(&second, 1));
    proto = static_cast<uint16_t>((first << 8) | second);
    taken = 2;
  }
  const ConstByteView rest = data.dropped(taken);
  if (rest.size() > out.size()) [[unlikely]] return Result::Dropped;
  const ByteView plain = out.first(rest.size());
  plain.copy_from(rest);
  rc4_.apply(plain);
  *protocol = proto;
  *length = static_cast<uint32_t>(rest.size());
  sanity_errors_ >>= 1;
  return Result::Ok;
}

void MppeDirection::wipe() {
  rc4_.wipe();
  wipe_bytes(ByteView(master_));
  wipe_bytes(ByteView(session_));
  started_ = false;
}

}  // namespace network::vpn::ppp
