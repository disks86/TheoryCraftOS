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

#include "Network/RemoteDesktop/Rdp/RdpUdp.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp::udp {

namespace {

// Sequence numbers wrap (RFC 793 3.3).
constexpr bool seq_lt(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }
constexpr bool seq_le(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) <= 0; }
constexpr bool seq_gt(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) > 0; }

// The exponent and logarithm tables of GF(2^8) with the reduction 0x1D (3.1.1.6.1.3). exp is defined over 0..509 so that the sum of two
// logarithms (and the difference plus 255) indexes it directly.
struct FieldTables {
  uint8_t exp[512] = {};
  uint8_t log[256] = {};
  constexpr FieldTables() {
    exp[0] = 1;
    for (uint32_t i = 1; i < 255; ++i) {
      const uint32_t t = static_cast<uint32_t>(exp[i - 1]) << 1;
      exp[i] = static_cast<uint8_t>((t & 0x100) ? ((t & 0xFF) ^ 0x1D) : t);
    }
    for (uint32_t i = 255; i < 512; ++i) exp[i] = exp[i - 255];
    for (uint32_t i = 0; i < 255; ++i) log[exp[i]] = static_cast<uint8_t>(i);
  }
};
constexpr FieldTables kField;

// Moves the unread tail of `buffer` (from `*at`) to its front once enough has been read.
void compact(ByteBuffer& buffer, uint64_t* at) {
  if (*at == buffer.size()) {
    buffer.clear();
    *at = 0;
    return;
  }
  if (*at < 65536 || *at < buffer.size() / 2) return;
  const ByteView v = buffer.writable_view();
  const uint64_t rest = buffer.size() - *at;
  for (uint64_t i = 0; i < rest; ++i) v[i] = v[*at + i];   // (moving left: forward copying is safe)
  buffer.truncate(rest);
  *at = 0;
}

}  // namespace

namespace fec {

uint8_t mul(uint8_t x, uint8_t y) {
  const uint8_t product = kField.exp[uint32_t{kField.log[x]} + kField.log[y]];
  return (x == 0) | (y == 0) ? 0 : product;
}

uint8_t div(uint8_t x, uint8_t y) {
  const uint8_t quotient = kField.exp[uint32_t{kField.log[x]} + 255 - kField.log[y]];
  return (x == 0) | (y == 0) ? 0 : quotient;
}

uint8_t next_index(uint8_t fec_index, uint32_t s1, uint32_t sn) {
  const uint8_t first = static_cast<uint8_t>(s1), last = static_cast<uint8_t>(sn);
  const bool inside = last >= first ? (fec_index >= first && fec_index <= last) : (fec_index >= first || fec_index <= last);
  return inside ? static_cast<uint8_t>(last + 1) : fec_index;
}

bool accumulate(ByteView out, uint8_t coefficient, ConstByteView payload) {
  if (payload.size() > 0xFFFF || out.size() < payload.size() + 2) [[unlikely]] return false;
  // (the RDPUDP_PAYLOAD_PREFIX, big-endian, then the payload; the zero padding adds nothing)
  out[0] ^= mul(coefficient, static_cast<uint8_t>(payload.size() >> 8));
  out[1] ^= mul(coefficient, static_cast<uint8_t>(payload.size()));
  const ByteView body = out.subview(2, payload.size());
  for (uint64_t i = 0; i < payload.size(); ++i) body[i] ^= mul(coefficient, payload[i]);
  return true;
}

}  // namespace fec

bool parse_datagram(ConstByteView bytes, Datagram* out) {
  Datagram d;
  ByteReader r(bytes);
  d.source_ack = r.be32();
  d.window = r.be16();
  d.flags = r.be16();
  if (!r.ok()) [[unlikely]] return false;
  if (d.flags & kFlagSyn) {
    // RDPUDP_SYNDATA_PAYLOAD, then the optional correlation ID and SYNEX; the rest is padding.
    d.initial_sn = r.be32();
    d.up_mtu = r.be16();
    d.down_mtu = r.be16();
    if (d.flags & kFlagCorrelationId) {
      d.correlation_id = r.take(16);
      r.skip(16);
    }
    if (d.flags & kFlagSynEx) {
      d.synex_flags = r.be16();
      d.version = r.be16();
      d.has_synex = true;
      if (!(d.flags & kFlagAck) && (d.synex_flags & kVersionInfoValid) && d.version == kVersion3) d.cookie_hash = r.take(32);
    }
    if (!r.ok()) [[unlikely]] return false;
    *out = d;
    return true;
  }
  if (d.flags & kFlagAck) {
    const uint16_t size = r.be16();
    if (size > kMaxAckVector) [[unlikely]] return false;
    d.ack_vector = r.take(size);
    r.skip((4 - (2u + size) % 4) % 4);
  }
  if (d.flags & kFlagAckOfAcks) d.ack_of_acks = r.be32();
  if (d.flags & kFlagData) {
    d.coded_sn = r.be32();
    d.source_start = r.be32();
    if (d.flags & kFlagFec) {
      d.range = r.u8();
      d.fec_index = r.u8();
      r.skip(2);
    }
    d.payload = r.rest();
  } else if (d.flags & kFlagFec) [[unlikely]] {
    return false;
  }
  if (!r.ok()) [[unlikely]] return false;
  *out = d;
  return true;
}

void make_correlation_id(uint8_t id[16]) {
  for (uint32_t i = 0; i < 16; ++i)
    if (id[i] == 0x0D) id[i] = 0x0E;
  if (id[0] == 0x00 || id[0] == 0xF4) id[0] = 0x01;
}

Connection::Connection(allocators::IAllocator& allocator, IDatagramOut& out, const ConnectionConfig& config)
    : allocator_(allocator), out_iface_(out), config_(config), stream_out_(allocator), stream_in_(allocator), datagrams_in_(allocator) {
  if (config_.mtu < kMinMtu) config_.mtu = kMinMtu;
  if (config_.mtu > kMaxMtu) config_.mtu = kMaxMtu;
  if (config_.max_version != kVersion1) config_.max_version = kVersion2;
  make_correlation_id(config_.correlation_id);
  mtu_ = config_.mtu;
}

uint32_t Connection::payload_limit() const {
  // The FEC header, the largest ACK vector this end sends (with its size and padding), the ack of acks, the FEC payload header (the larger
  // of the two payload headers) and the FEC prefix: a packet's FEC Packet must fit the MTU as well.
  constexpr uint32_t kAckRoom = (2 + kMaxAckBytes + 3) & ~3u;
  return mtu_ - kHeaderBytes - kAckRoom - 4 - 12 - 2;
}

uint32_t Connection::rto_ms() const {
  const uint32_t twice = srtt_ms_ * 2;
  return twice > min_rto_ms() ? twice : min_rto_ms();
}

uint32_t Connection::delayed_ack_ms() const {
  if (version_ < kVersion2) return 200;
  const uint32_t half = srtt_ms_ / 2;
  return half < 50 ? 50 : half > 200 ? 200 : half;
}

uint16_t Connection::advertised_window() const {
  const uint32_t held = seq_le(rcv_next_, rcv_high_) ? rcv_high_ - rcv_next_ + 1 : 0;
  const uint32_t limit = payload_limit();
  const uint32_t unread = config_.lossy ? datagrams_unread_ : static_cast<uint32_t>((readable() + limit - 1) / limit);
  const uint32_t used = held + unread;
  return static_cast<uint16_t>(used >= kReceiveWindow ? 0 : kReceiveWindow - used);
}

bool Connection::transmit(ConstByteView datagram, uint64_t now_ms) {
  // (a datagram the socket refuses is lost on the way, as any other: the timers and the peer's ACKs deal with it)
  (void)out_iface_.send_datagram(datagram);
  ++stats_.sent;
  last_sent_ms_ = now_ms;
  return true;
}

bool Connection::start(uint64_t now_ms) {
  if (state_ != State::Idle) [[unlikely]] return false;
  snd_una_ = snd_next_ = coded_next_ = config_.initial_sn + 1;
  aoa_sent_ = config_.initial_sn;
  state_ = State::SynSent;
  last_heard_ms_ = now_ms;
  syn_sent_ms_ = now_ms;
  syn_attempts_ = 1;
  return send_syn();
}

bool Connection::send_syn() {
  // 3.1.5.1.1: the FEC header (snSourceAck -1), SYNDATA, the correlation ID, SYNEX; zero-padded to the MTU.
  ByteWriter w(ByteView(scratch_).first(config_.mtu));
  w.be32(0xFFFFFFFFu);
  w.be16(kReceiveWindow);
  w.be16(static_cast<uint16_t>(kFlagSyn | kFlagCorrelationId | kFlagSynEx | (config_.lossy ? kFlagSynLossy : 0)));
  w.be32(config_.initial_sn);
  w.be16(config_.mtu);
  w.be16(config_.mtu);
  w.bytes(ConstByteView(config_.correlation_id));
  w.zeros(16);
  w.be16(kVersionInfoValid);
  w.be16(config_.max_version);
  w.zeros(w.space());
  if (!w.ok()) [[unlikely]] return false;
  return transmit(w.written(), syn_sent_ms_);
}

bool Connection::receive(ConstByteView bytes, uint64_t now_ms) {
  if (state_ == State::Closed || state_ == State::Idle) return state_ != State::Closed;
  Datagram d;
  if (!parse_datagram(bytes, &d)) [[unlikely]] return true;   // (dropped, 5.1.2)
  if (state_ == State::SynSent) {
    if ((d.flags & (kFlagSyn | kFlagAck)) != (kFlagSyn | kFlagAck) || d.source_ack != config_.initial_sn) [[unlikely]] return true;
    last_heard_ms_ = now_ms;
    ++stats_.received;
    return handle_syn_ack(d, now_ms);
  }
  last_heard_ms_ = now_ms;
  ++stats_.received;
  if (d.flags & kFlagSyn) {   // the SYN+ACK again: the ACK that completes the handshake was lost
    if (d.flags & kFlagAck) (void)send_ack_only(now_ms, false);
    return !closed();
  }
  if (d.flags & kFlagCwr) cn_pending_ = false;
  if (d.flags & kFlagAck) handle_ack(d, now_ms);
  if (closed()) return false;
  if (d.flags & kFlagData) {
    if (d.flags & kFlagFec) handle_fec(d, now_ms);
    else handle_source(d.source_start, d.payload, now_ms, false);
  }
  if (!flush(now_ms)) return false;
  // Acknowledge every second packet at once, and anything out of the ordinary; the others after the delayed-ACK time.
  if (unacked_received_ >= 2) {
    if (!send_ack_only(now_ms, false)) return false;
  } else if (unacked_received_ && !ack_due_ms_) {
    ack_due_ms_ = now_ms + delayed_ack_ms();
  }
  return !closed();
}

bool Connection::handle_syn_ack(const Datagram& d, uint64_t now_ms) {
  // 3.1.1.3: the MTUs the server settled on, which this end keeps to; 1.7: the version (1 without SYNEX).
  if (d.up_mtu < kMinMtu || d.up_mtu > kMaxMtu || d.down_mtu < kMinMtu || d.down_mtu > kMaxMtu) [[unlikely]] {
    fail();
    return false;
  }
  uint16_t version = kVersion1;
  if (d.has_synex && (d.synex_flags & kVersionInfoValid)) {
    if ((d.version != kVersion1 && d.version != kVersion2) || d.version > config_.max_version) [[unlikely]] {
      fail();
      return false;
    }
    version = d.version;
  }
  version_ = version;
  mtu_ = d.up_mtu < config_.mtu ? d.up_mtu : config_.mtu;
  peer_window_ = d.window;
  rcv_next_ = d.initial_sn + 1;
  rcv_high_ = rcv_floor_ = d.initial_sn;
  state_ = State::Established;
  if (!send_ack_only(now_ms, false)) return false;
  return flush(now_ms);
}

void Connection::acknowledge_packet(OutSlot& slot, uint64_t now_ms, bool delayed) {
  slot.acked = true;
  if (!in_recovery_) {   // (the congestion window grows with each packet acknowledged: slow start, then one packet per window)
    if (cwnd_ < ssthresh_) ++cwnd_;
    else if (++cwnd_count_ >= cwnd_) {
      cwnd_count_ = 0;
      ++cwnd_;
    }
    if (cwnd_ > kRing / 2) cwnd_ = kRing / 2;
  }
  if (slot.attempts == 1 && !delayed) {   // (Karn: only packets sent once, and ACKs that were not held back)
    const uint64_t elapsed = now_ms - slot.sent_ms;
    const uint32_t sample = elapsed > 60000 ? 60000 : static_cast<uint32_t>(elapsed);
    if (srtt_ms_ == 0) {
      srtt_ms_ = sample ? sample : 1;
      rttvar_ms_ = sample / 2;
    } else {
      const uint32_t deviation = srtt_ms_ > sample ? srtt_ms_ - sample : sample - srtt_ms_;
      rttvar_ms_ = (3 * rttvar_ms_ + deviation) / 4;
      srtt_ms_ = (7 * srtt_ms_ + sample) / 8;
      if (!srtt_ms_) srtt_ms_ = 1;
    }
  }
}

void Connection::on_loss(uint64_t now_ms) {
  (void)now_ms;
  if (in_recovery_) return;   // (one reaction per round trip, 3.1.1.8)
  ssthresh_ = cwnd_ / 2 < 2 ? 2 : cwnd_ / 2;
  cwnd_ = ssthresh_;
  cwnd_count_ = 0;
  in_recovery_ = true;
  recovery_sn_ = snd_next_;
  send_cwr_ = true;
  ++stats_.congestion_events;
}

void Connection::handle_ack(const Datagram& d, uint64_t now_ms) {
  peer_window_ = d.window;
  // The vector ends at snSourceAck; everything before its first element was received (it starts after the peer's lowest expected packet,
  // or after the ack of acks this end sent).
  uint32_t total = 0;
  for (uint8_t element : d.ack_vector) {
    const uint32_t run = element & 0x3F;
    if (run == 0) [[unlikely]] return;
    total += run;
  }
  const uint32_t last = d.source_ack;
  if (seq_gt(last, snd_next_ - 1) || total > kMaxAckVector * 63) [[unlikely]] return;   // (acknowledges what was never sent: ignored, 5.1.1)
  const uint32_t first = last - total + 1;
  const bool delayed = (d.flags & kFlagAckDelayed) != 0;
  for (uint32_t sn = snd_una_; seq_lt(sn, first) && seq_lt(sn, snd_next_); ++sn) {
    OutSlot& slot = out_slot(sn);
    if (slot.used && slot.sn == sn && !slot.acked) acknowledge_packet(slot, now_ms, delayed);
  }
  uint32_t sn = first;
  uint32_t highest_acked = snd_una_ - 1;
  bool any_acked = false;
  for (uint8_t element : d.ack_vector) {
    const bool received = (element >> 6) == kStateReceived;
    for (uint32_t i = 0; i < (element & 0x3Fu); ++i, ++sn) {
      if (!received || seq_lt(sn, snd_una_) || !seq_lt(sn, snd_next_)) continue;
      OutSlot& slot = out_slot(sn);
      if (!slot.used || slot.sn != sn) continue;
      if (!slot.acked) acknowledge_packet(slot, now_ms, delayed);
      highest_acked = sn;
      any_acked = true;
    }
  }
  // A packet with three later ones acknowledged is lost (3.1.1.4.1): sent again at once (reliable) or given up (lossy).
  if (any_acked) {
    uint32_t later = 0;
    for (uint32_t s = highest_acked; seq_le(snd_una_, s); --s) {
      OutSlot& slot = out_slot(s);
      if (!slot.used || slot.sn != s) continue;
      if (slot.acked) {
        ++later;
        continue;
      }
      if (later >= 3 && slot.later_acked < 3) {
        slot.later_acked = 3;
        on_loss(now_ms);
        if (config_.lossy) {
          slot.acked = true;
          ++stats_.given_up;
        } else {
          slot.lost = true;   // (flush() sends it again)
        }
      }
      if (s == snd_una_) break;
    }
  }
  if ((d.flags & kFlagCn) && !(cwr_sent_ && seq_lt(last, cwr_sn_))) on_loss(now_ms);
  while (seq_lt(snd_una_, snd_next_)) {
    OutSlot& slot = out_slot(snd_una_);
    if (slot.used && slot.sn == snd_una_ && !slot.acked) break;
    slot.used = false;
    ++snd_una_;
  }
  if (in_recovery_ && seq_le(recovery_sn_, snd_una_)) in_recovery_ = false;
}

void Connection::handle_source(uint32_t sn, ConstByteView payload, uint64_t now_ms, bool recovered) {
  if (payload.size() > kMaxDatagram) [[unlikely]] return;
  (void)recovered;
  ++unacked_received_;   // (a recovered packet is acknowledged as well: the sender need not send it again)
  if (seq_lt(sn, rcv_next_)) {   // (delivered or given up already: a duplicate, whose ACK may have been lost)
    ++stats_.duplicates;
    unacked_received_ = unacked_received_ < 2 ? 2 : unacked_received_;
    return;
  }
  if (sn - rcv_next_ >= kReceiveWindow) {
    if (!config_.lossy) [[unlikely]] return;   // (outside the window: discarded, 3.1.5.3.3)
    // Lossy: the right edge of the window moves on, giving up what is missing before it (3.1.1.1).
    while (sn - rcv_next_ >= kReceiveWindow) {
      InSlot& slot = in_slot(rcv_next_);
      if (!(slot.present && slot.sn == rcv_next_)) {
        ++stats_.given_up;
        gap_ = true;
      }
      ++rcv_next_;
      deliver_in_order(now_ms);
    }
  }
  InSlot& slot = in_slot(sn);
  if (slot.present && slot.sn == sn) {
    ++stats_.duplicates;
    unacked_received_ = unacked_received_ < 2 ? 2 : unacked_received_;
    return;
  }
  slot.sn = sn;
  slot.length = static_cast<uint16_t>(payload.size());
  slot.present = true;
  slot.delivered = false;
  (void)ByteView(slot.data).copy_from(payload);
  if (seq_gt(sn, rcv_high_)) rcv_high_ = sn;
  if (sn != rcv_next_) unacked_received_ = unacked_received_ < 2 ? 2 : unacked_received_;   // (out of order: acknowledged at once)
  deliver_in_order(now_ms);
}

void Connection::deliver_in_order(uint64_t now_ms) {
  for (;;) {
    InSlot& slot = in_slot(rcv_next_);
    if (!slot.present || slot.sn != rcv_next_) break;
    const ConstByteView data = ConstByteView(slot.data).first(slot.length);
    if (config_.lossy) {
      if (!datagrams_in_.put8(gap_ ? 1 : 0) || !datagrams_in_.put8(static_cast<uint8_t>(slot.length >> 8)) ||
          !datagrams_in_.put8(static_cast<uint8_t>(slot.length)) || !datagrams_in_.append(data)) [[unlikely]] {
        fail();
        return;
      }
      gap_ = false;
      ++datagrams_unread_;
    } else {
      if (stream_in_.size() - stream_read_ + data.size() > kMaxStream || !stream_in_.append(data)) [[unlikely]] {
        fail();
        return;
      }
    }
    slot.delivered = true;
    ++rcv_next_;
  }
  // A packet waits while one before it is missing: three later ones mean a loss (3.1.1.4.1), reported with CN until a CWR comes.
  if (seq_le(rcv_next_, rcv_high_)) {
    uint32_t later = 0;
    for (uint32_t s = rcv_next_ + 1; seq_le(s, rcv_high_); ++s) {
      const InSlot& other = in_slot(s);
      later += other.present && other.sn == s;
    }
    if (later >= 3) cn_pending_ = true;
    if (!reorder_since_ms_) reorder_since_ms_ = now_ms ? now_ms : 1;
  } else {
    reorder_since_ms_ = 0;
  }
}

void Connection::handle_fec(const Datagram& d, uint64_t now_ms) {
  // 3.1.1.6.3: with exactly one packet of the range missing (and the others still held), it is the FEC payload minus the others' share,
  // divided by its coefficient.
  const uint32_t count = uint32_t{d.range} + 1;
  if (count > kReceiveWindow || d.payload.size() < 2 || d.payload.size() > kMaxDatagram + 2) [[unlikely]] return;
  uint32_t missing = 0, missing_count = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t sn = d.source_start + i;
    const InSlot& slot = in_slot(sn);
    if (slot.present && slot.sn == sn) continue;
    if (seq_lt(sn, rcv_next_) || seq_le(sn, rcv_high_ - kRing)) return;   // (given up, or no longer held: nothing to recover into)
    missing = sn;
    ++missing_count;
  }
  if (missing_count != 1) return;
  const ByteView buffer = ByteView(scratch_).first(d.payload.size());
  (void)buffer.copy_from(d.payload);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t sn = d.source_start + i;
    if (sn == missing) continue;
    const InSlot& slot = in_slot(sn);
    if (!fec::accumulate(buffer, fec::coefficient(d.fec_index, sn), ConstByteView(slot.data).first(slot.length))) [[unlikely]] return;
  }
  const uint8_t c = fec::coefficient(d.fec_index, missing);
  if (c == 0) [[unlikely]] return;
  for (uint8_t& b : buffer) b = fec::div(b, c);
  const uint32_t length = uint32_t{buffer[0]} << 8 | buffer[1];
  if (length > buffer.size() - 2) [[unlikely]] return;   // (not a packet: the FEC payload was damaged)
  ++stats_.fec_recovered;
  handle_source(missing, ConstByteView(buffer).subview(2, length), now_ms, true);
}

bool Connection::write_ack_part(ByteView buffer, uint16_t extra, uint64_t* length) {
  // The ACK vector: the states from after rcv_floor_ (and within what is still held) up to the highest packet seen, oldest first, as runs
  // of up to 63; built from the newest end so that a vector too long for kMaxAckBytes drops the oldest runs (packets acknowledged before).
  uint32_t floor = rcv_floor_;
  if (rcv_high_ - floor > kRing - 1) floor = rcv_high_ - (kRing - 1);
  uint8_t runs[kMaxAckBytes];
  uint32_t run_count = 0;
  for (uint32_t sn = rcv_high_; seq_gt(sn, floor); --sn) {
    const InSlot& slot = in_slot(sn);
    const uint8_t state = slot.present && slot.sn == sn ? kStateReceived : kStateNotYetReceived;
    if (run_count && (runs[run_count - 1] >> 6) == state && (runs[run_count - 1] & 0x3F) < 63) {
      ++runs[run_count - 1];
      continue;
    }
    if (run_count == kMaxAckBytes) break;
    runs[run_count++] = static_cast<uint8_t>(state << 6 | 1);
  }
  const bool aoa = snd_una_ - 1 != aoa_sent_ || ++aoa_countdown_ >= 20;
  const uint16_t flags = static_cast<uint16_t>(kFlagAck | extra | (cn_pending_ ? kFlagCn : 0) | (aoa ? kFlagAckOfAcks : 0));
  const uint16_t window = advertised_window();
  ByteWriter w(buffer);
  w.be32(rcv_high_);
  w.be16(window);
  w.be16(flags);
  w.be16(static_cast<uint16_t>(run_count));
  for (uint32_t i = run_count; i > 0; --i) w.u8(runs[i - 1]);
  w.zeros((4 - (2 + run_count) % 4) % 4);
  if (aoa) w.be32(snd_una_ - 1);
  if (!w.ok()) [[unlikely]] return false;
  if (aoa) {
    aoa_sent_ = snd_una_ - 1;
    aoa_countdown_ = 0;
  }
  window_sent_ = window;
  *length = w.position();
  unacked_received_ = 0;
  ack_due_ms_ = 0;
  return true;
}

bool Connection::send_ack_only(uint64_t now_ms, bool delayed) {
  uint64_t length = 0;
  if (!write_ack_part(ByteView(scratch_), delayed ? kFlagAckDelayed : 0, &length)) [[unlikely]] {
    fail();
    return false;
  }
  return transmit(ConstByteView(scratch_).first(length), now_ms);
}

bool Connection::send_source(OutSlot& slot, uint64_t now_ms) {
  const bool cwr = send_cwr_;
  uint64_t length = 0;
  if (!write_ack_part(ByteView(scratch_), static_cast<uint16_t>(kFlagData | (cwr ? kFlagCwr : 0)), &length)) [[unlikely]] {
    fail();
    return false;
  }
  ByteWriter w(ByteView(scratch_).subview(length));
  w.be32(coded_next_++);
  w.be32(slot.sn);
  w.bytes(ConstByteView(slot.data).first(slot.length));
  if (!w.ok()) [[unlikely]] {
    fail();
    return false;
  }
  if (cwr) {
    send_cwr_ = false;
    cwr_sent_ = true;
    cwr_sn_ = slot.sn;
  }
  ++slot.attempts;
  slot.sent_ms = now_ms;
  const uint32_t shift = slot.attempts > 4 ? 4 : slot.attempts - 1u;
  const uint64_t wait = uint64_t{rto_ms()} << shift;
  slot.deadline_ms = now_ms + (wait > 8000 ? 8000 : wait);
  return transmit(ConstByteView(scratch_).first(length + w.position()), now_ms);
}

bool Connection::send_fec(uint64_t now_ms) {
  // The unacknowledged packets among the last block, from the first of them to the newest (a range of consecutive packets).
  const uint32_t last = snd_next_ - 1;
  uint32_t first = snd_next_ - fec_count_;
  fec_count_ = 0;
  if (seq_lt(first, snd_una_)) first = snd_una_;
  while (seq_le(first, last) && out_slot(first).acked) ++first;
  if (seq_gt(first, last)) return true;
  uint32_t longest = 0;
  for (uint32_t sn = first; seq_le(sn, last); ++sn) longest = out_slot(sn).length > longest ? out_slot(sn).length : longest;
  fec_index_ = fec::next_index(fec_index_, first, last);
  uint64_t length = 0;
  if (!write_ack_part(ByteView(scratch_), kFlagData | kFlagFec, &length)) [[unlikely]] {
    fail();
    return false;
  }
  ByteWriter w(ByteView(scratch_).subview(length));
  w.be32(coded_next_++);
  w.be32(first);
  w.u8(static_cast<uint8_t>(last - first));
  w.u8(fec_index_);
  w.zeros(2);
  const ByteView body = w.reserve(longest + 2);
  if (!w.ok()) [[unlikely]] {
    fail();
    return false;
  }
  body.fill(0);
  for (uint32_t sn = first; seq_le(sn, last); ++sn) {
    const OutSlot& slot = out_slot(sn);
    if (!fec::accumulate(body, fec::coefficient(fec_index_, sn), ConstByteView(slot.data).first(slot.length))) [[unlikely]] {
      fail();
      return false;
    }
  }
  ++stats_.fec_sent;
  return transmit(ConstByteView(scratch_).first(length + w.position()), now_ms);
}

uint64_t Connection::unacknowledged() const {
  uint64_t total = stream_out_.size() - stream_out_at_;
  for (uint32_t sn = snd_una_; seq_lt(sn, snd_next_); ++sn) {
    const OutSlot& slot = out_[sn & (kRing - 1)];
    if (slot.used && slot.sn == sn && !slot.acked) total += slot.length;
  }
  return total;
}

bool Connection::flush(uint64_t now_ms) {
  if (state_ != State::Established) return state_ != State::Closed;
  // Packets due again (lost, or their timer ran out).
  for (uint32_t sn = snd_una_; seq_lt(sn, snd_next_); ++sn) {
    OutSlot& slot = out_slot(sn);
    if (!slot.used || slot.sn != sn || slot.acked || (!slot.lost && now_ms < slot.deadline_ms)) continue;
    if (config_.lossy) {   // (never sent again: given up once it should have been acknowledged)
      slot.acked = true;
      ++stats_.given_up;
      continue;
    }
    if (slot.attempts > kRetransmitLimit) {   // (3.1.5.4.1)
      fail();
      return false;
    }
    if (!slot.lost) on_loss(now_ms);   // (a timeout: the window shrinks and the next packet carries CWR, 3.1.1.8)
    slot.lost = false;
    ++stats_.retransmitted;
    if (!send_source(slot, now_ms)) return false;
  }
  while (seq_lt(snd_una_, snd_next_)) {   // (given-up packets at the front free their room)
    OutSlot& slot = out_slot(snd_una_);
    if (slot.used && slot.sn == snd_una_ && !slot.acked) break;
    slot.used = false;
    ++snd_una_;
  }
  if (config_.lossy) return true;
  // New packets from the stream, while the congestion window and the peer's window have room (3.1.1.7).
  const uint32_t limit = payload_limit();
  while (stream_out_at_ < stream_out_.size()) {
    const uint32_t in_flight = snd_next_ - snd_una_;
    if (in_flight >= cwnd_ || in_flight >= peer_window_ || in_flight >= kRing - 1) break;
    OutSlot& slot = out_slot(snd_next_);
    const uint64_t left = stream_out_.size() - stream_out_at_;
    const uint32_t n = left < limit ? static_cast<uint32_t>(left) : limit;
    slot.sn = snd_next_++;
    slot.length = static_cast<uint16_t>(n);
    slot.attempts = 0;
    slot.used = true;
    slot.acked = false;
    slot.lost = false;
    slot.later_acked = 0;
    (void)ByteView(slot.data).copy_from(stream_out_.view().subview(stream_out_at_, n));
    stream_out_at_ += n;
    if (!send_source(slot, now_ms)) return false;
    if (config_.fec && ++fec_count_ >= kFecBlock && !send_fec(now_ms)) return false;
  }
  compact(stream_out_, &stream_out_at_);
  return true;
}

bool Connection::write(ConstByteView data, uint64_t now_ms) {
  if (config_.lossy || closed()) [[unlikely]] return false;
  if (data.size() > kMaxStream - (stream_out_.size() - stream_out_at_)) [[unlikely]] return false;
  if (!stream_out_.append(data)) [[unlikely]] return false;
  return flush(now_ms);
}

uint64_t Connection::read(ByteView out) {
  const uint64_t n = readable() < out.size() ? readable() : out.size();
  (void)out.copy_from(stream_in_.view().subview(stream_read_, n));
  stream_read_ += n;
  compact(stream_in_, &stream_read_);
  return n;
}

bool Connection::send_datagram(ConstByteView data, uint64_t now_ms) {
  if (!config_.lossy || !established() || data.size() > payload_limit()) [[unlikely]] return false;
  const uint32_t in_flight = snd_next_ - snd_una_;
  if (in_flight >= cwnd_ || in_flight >= peer_window_ || in_flight >= kRing - 1) return false;   // (no room: dropped, as the mode allows)
  OutSlot& slot = out_slot(snd_next_);
  slot.sn = snd_next_++;
  slot.length = static_cast<uint16_t>(data.size());
  slot.attempts = 0;
  slot.used = true;
  slot.acked = false;
  slot.later_acked = 0;
  (void)ByteView(slot.data).copy_from(data);
  if (!send_source(slot, now_ms)) return false;
  // (the lossy packets are given up after twice the retransmit time: their acknowledgements are only for the congestion control)
  slot.deadline_ms = now_ms + 2ull * rto_ms();
  if (config_.fec && ++fec_count_ >= kFecBlock && !send_fec(now_ms)) return false;
  return true;
}

bool Connection::take_datagram(ByteBuffer* out, bool* gap) {
  if (datagrams_read_ >= datagrams_in_.size()) return false;
  ByteReader r(datagrams_in_.view().subview(datagrams_read_));
  const uint8_t gap_flag = r.u8();
  const uint16_t length = r.be16();
  const ConstByteView data = r.take(length);
  if (!r.ok() || !out->append(data)) [[unlikely]] return false;
  datagrams_read_ += 3u + length;
  if (gap) *gap = gap_flag != 0;
  --datagrams_unread_;
  compact(datagrams_in_, &datagrams_read_);
  return true;
}

bool Connection::poll(uint64_t now_ms) {
  switch (state_) {
    case State::Idle: return true;
    case State::Closed: return false;
    case State::SynSent:
      if (now_ms - syn_sent_ms_ < kSynIntervalMs) return true;
      if (syn_attempts_ >= kSynAttempts) {   // (no answer: the server cannot be reached over UDP)
        fail();
        return false;
      }
      ++syn_attempts_;
      syn_sent_ms_ = now_ms;
      return send_syn();
    case State::Established: break;
  }
  if (now_ms - last_heard_ms_ > kPeerTimeoutMs) {   // (3.1.6.2)
    fail();
    return false;
  }
  // Lossy: a gap that waited long enough is given up, and what came after it delivered.
  if (config_.lossy && reorder_since_ms_ && now_ms - reorder_since_ms_ >= (srtt_ms_ > 50 ? srtt_ms_ * 2 : 100)) {
    while (seq_le(rcv_next_, rcv_high_)) {
      const InSlot& slot = in_slot(rcv_next_);
      if (slot.present && slot.sn == rcv_next_) break;
      ++stats_.given_up;
      gap_ = true;
      ++rcv_next_;
    }
    reorder_since_ms_ = 0;
    deliver_in_order(now_ms);
  }
  if (!flush(now_ms)) return false;
  if (ack_due_ms_ && now_ms >= ack_due_ms_ && !send_ack_only(now_ms, true)) return false;
  // The window reopened after the program read (3.1.5.3.4), or nothing was sent for a while (a keepalive, 3.1.1.9).
  if ((window_sent_ < kReceiveWindow / 2 && advertised_window() >= kReceiveWindow / 2) || now_ms - last_sent_ms_ >= kKeepaliveMs)
    return send_ack_only(now_ms, false);
  return !closed();
}

}  // namespace network::remote::rdp::udp
