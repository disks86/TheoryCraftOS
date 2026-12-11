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

// The RDP UDP transport (MS-RDPEUDP, versions 1 and 2), client side: the transport a multitransport tunnel (Rdp/RdpMultitransport.hpp)
// runs on. See docs/RemoteDesktop.md.
//
// Every datagram starts with the RDPUDP_FEC_HEADER (snSourceAck, uReceiveWindowSize, uFlags; all fields of this protocol are big-endian).
// The client sends a SYN (with RDPUDP_SYNDATA_PAYLOAD: its random initial sequence number and MTUs, a correlation ID, and
// RDPUDP_SYNDATAEX_PAYLOAD offering version 2; SYNLOSSY for the lossy mode), zero-padded to the MTU and sent again every second until the
// SYN+ACK comes (at most kSynAttempts times: then the transport is Closed and the caller falls back to TCP). The SYN+ACK gives the server's
// initial sequence number, the MTUs both ends keep to and the version (1 without SYNEX); an ACK completes the handshake.
//
// Data: each Source Packet (RDPUDP_SOURCE_PAYLOAD_HEADER: the coded and the source sequence numbers) carries at most payload_limit() bytes
// and an ACK vector (RDPUDP_ACK_VECTOR_HEADER: run-length coded states, ending at snSourceAck); RDPUDP_ACK_OF_ACKVECTOR_HEADER tells the
// peer where its vectors may start. Reliable mode (RDP-UDP-R) is a byte stream: write() cuts it into packets and they are sent again until
// acknowledged; lossy mode (RDP-UDP-L) carries datagrams (send_datagram()), never sent again, delivered in order with the missing ones
// skipped once an out-of-order timer runs out (or the window's right edge pushes them out).
//
// Loss: a packet is lost when three later ones were acknowledged (3.1.1.4.1), or when the retransmit timer (max(minimum, 2 x RTT): 500 ms
// in version 1, 300 ms in version 2, doubling for each attempt) fires; after kRetransmitLimit attempts the connection is Closed. The RTT is
// measured on packets sent once whose ACK was not delayed (RDPUDP_FLAG_ACKDELAYED). Congestion control is NewReno-like (a window of
// packets: slow start, then one packet per RTT; halved at most once per RTT on a loss or the receiver's RDPUDP_FLAG_CN, answered with
// RDPUDP_FLAG_CWR). The receiver reports losses with CN until a CWR comes, honours the peer's receive window, acknowledges every second
// packet at once and the others after the delayed-ACK time (200 ms in version 1; version 2: half the RTT within 50..200 ms), and sends an
// ACK as a keepalive when it has sent nothing for kKeepaliveMs; a peer silent for kPeerTimeoutMs (65 s) closes the connection.
//
// FEC (3.1.1.6): after every kFecBlock source packets an FEC Packet covering the unacknowledged ones among them is sent: the linear
// combination over GF(2^8) (reduction polynomial 0x11D) of the packets with their RDPUDP_PAYLOAD_PREFIX, with the coefficients
// 1 / (uFecIndex ^ (sn & 0xFF)). A receiver that misses exactly one packet of an FEC Packet's range and holds the others recovers it
// (FEC Packets are neither acknowledged nor sent again).
//
// Version 3 (MS-RDPEUDP2, a different data transfer) is not offered.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace network::remote::rdp::udp {

// uFlags (2.2.2.1)
constexpr uint16_t kFlagSyn = 0x0001, kFlagFin = 0x0002, kFlagAck = 0x0004, kFlagData = 0x0008, kFlagFec = 0x0010, kFlagCn = 0x0020,
                   kFlagCwr = 0x0040, kFlagAckOfAcks = 0x0100, kFlagSynLossy = 0x0200, kFlagAckDelayed = 0x0400, kFlagCorrelationId = 0x0800,
                   kFlagSynEx = 0x1000;
// uSynExFlags and uUdpVer (2.2.2.9)
constexpr uint16_t kVersionInfoValid = 0x0001;
constexpr uint16_t kVersion1 = 0x0001, kVersion2 = 0x0002, kVersion3 = 0x0101;
// VECTOR_ELEMENT_STATE (2.2.1.1)
constexpr uint8_t kStateReceived = 0, kStateNotYetReceived = 3;
constexpr uint16_t kMinMtu = 1132, kMaxMtu = 1232;
constexpr uint32_t kMaxAckVector = 2048;   // uAckVectorSize at most (2.2.2.7)
constexpr uint32_t kHeaderBytes = 8;       // RDPUDP_FEC_HEADER

// --- FEC arithmetic over GF(2^8) (3.1.1.6.1), with the tables of 3.1.1.6.1.3.
namespace fec {
uint8_t mul(uint8_t x, uint8_t y);
uint8_t div(uint8_t x, uint8_t y);   // 0 when either is 0
// The coefficient of the source packet `source_sn` in an FEC Packet with `fec_index` (3.1.1.6.4): 1 / (fec_index ^ (source_sn & 0xFF)).
inline uint8_t coefficient(uint8_t fec_index, uint32_t source_sn) { return div(1, static_cast<uint8_t>(fec_index ^ (source_sn & 0xFF))); }
// The uFecIndex for an FEC Packet over s1..sn, from the previous one (3.1.1.6.4: moved past the range when it falls inside it).
uint8_t next_index(uint8_t fec_index, uint32_t s1, uint32_t sn);
// out ^= coefficient * (prefix(payload) | payload), zero-padded: the encoding step for one source packet (out is as long as the longest
// prefixed packet of the range). False if `out` is shorter than the prefixed payload.
[[nodiscard]] bool accumulate(ByteView out, uint8_t coefficient, ConstByteView payload);
}  // namespace fec

// One datagram, parsed (views into it).
struct Datagram {
  uint32_t source_ack = 0;
  uint16_t window = 0, flags = 0;
  // SYN and SYN+ACK
  uint32_t initial_sn = 0;
  uint16_t up_mtu = 0, down_mtu = 0;
  ConstByteView correlation_id;   // 16 bytes with kFlagCorrelationId
  uint16_t synex_flags = 0, version = 0;
  bool has_synex = false;
  ConstByteView cookie_hash;      // 32 bytes (version 3 only)
  // ACK
  ConstByteView ack_vector;       // the elements
  uint32_t ack_of_acks = 0;
  // DATA: a source packet or an FEC packet (kFlagFec)
  uint32_t coded_sn = 0, source_start = 0;
  uint8_t range = 0, fec_index = 0;
  ConstByteView payload;
};
// Parses a datagram. False if it is cut short or its structures are not valid.
[[nodiscard]] bool parse_datagram(ConstByteView bytes, Datagram* out);

// Where datagrams go (the UDP socket). False if one could not be sent now (it counts as lost).
class IDatagramOut {
 public:
  virtual bool send_datagram(ConstByteView datagram) = 0;

 protected:
  ~IDatagramOut() = default;
};

struct ConnectionConfig {
  bool lossy = false;                 // RDP-UDP-L (SYNLOSSY)
  uint16_t max_version = kVersion2;
  uint16_t mtu = kMaxMtu;             // offered up and down
  uint32_t initial_sn = 0;            // random
  uint8_t correlation_id[16] = {};    // random, as 2.2.2.8 restricts it (see make_correlation_id)
  bool fec = true;                    // send FEC Packets
};
// Makes a correlation ID from 16 random bytes: the first neither 0x00 nor 0xF4, no byte 0x0D.
void make_correlation_id(uint8_t id[16]);

class Connection {
 public:
  enum class State : uint8_t { Idle, SynSent, Established, Closed };
  static constexpr uint32_t kRing = 128;            // packets kept on each side (a power of two)
  static constexpr uint16_t kReceiveWindow = 64;    // advertised
  static constexpr uint32_t kSynAttempts = 5, kSynIntervalMs = 1000;
  static constexpr uint32_t kRetransmitLimit = 5;
  static constexpr uint32_t kKeepaliveMs = 3000, kPeerTimeoutMs = 65000;
  static constexpr uint32_t kFecBlock = 8;
  static constexpr uint32_t kMaxAckBytes = 70;      // the most ACK vector elements this end sends in one datagram
  static constexpr uint32_t kMaxDatagram = kMaxMtu;
  static constexpr uint64_t kMaxStream = 4u << 20;  // reliable mode: bytes received and not read, and bytes written and not sent

  Connection(allocators::IAllocator& allocator, IDatagramOut& out, const ConnectionConfig& config);
  Connection(const Connection&) = delete;
  Connection& operator=(const Connection&) = delete;

  // Sends the SYN. False if it could not be sent or memory ran out.
  [[nodiscard]] bool start(uint64_t now_ms);
  // A datagram from the server. Malformed or unexpected ones are dropped (5.1.2). False once the connection is Closed.
  bool receive(ConstByteView datagram, uint64_t now_ms);
  // Timers: the SYN, retransmissions, delayed ACKs, keepalives, the lossy out-of-order timer; and the packets waiting for room. False once
  // the connection is Closed.
  bool poll(uint64_t now_ms);
  // Ends it: nothing more is sent or taken.
  void close() { state_ = State::Closed; }

  State state() const { return state_; }
  bool established() const { return state_ == State::Established; }
  bool closed() const { return state_ == State::Closed; }
  bool lossy() const { return config_.lossy; }
  uint16_t version() const { return version_; }
  uint16_t mtu() const { return mtu_; }
  // The most a packet carries (and so the largest lossy datagram).
  uint32_t payload_limit() const;
  // The smoothed RTT (0 before a measurement).
  uint32_t rtt_ms() const { return srtt_ms_; }

  // Reliable mode: queues bytes of the stream (all or none; false if more than kMaxStream would wait, or memory ran out).
  [[nodiscard]] bool write(ConstByteView data, uint64_t now_ms);
  // Reliable mode: the bytes received in order and not read yet; read() takes up to out.size() of them.
  uint64_t readable() const { return stream_in_.size() - stream_read_; }
  uint64_t read(ByteView out);
  // Bytes written and not yet acknowledged (reliable mode).
  uint64_t unacknowledged() const;
  // Lossy mode: sends one datagram of at most payload_limit() bytes (false if it is too long, or there is no room now: it is dropped).
  [[nodiscard]] bool send_datagram(ConstByteView data, uint64_t now_ms);
  // Lossy mode: the next datagram received (in order), appended to `out`; false if none. *gap: datagrams before it were given up.
  bool take_datagram(ByteBuffer* out, bool* gap);

  // Statistics (the tests and the status line).
  struct Stats {
    uint64_t sent = 0, received = 0, retransmitted = 0, fec_sent = 0, fec_recovered = 0, given_up = 0, duplicates = 0, congestion_events = 0;
  };
  const Stats& stats() const { return stats_; }

 private:
  struct OutSlot {
    uint32_t sn = 0;
    uint16_t length = 0;
    uint8_t attempts = 0;           // times sent
    bool used = false, acked = false;
    bool lost = false;              // three later packets were acknowledged: sent again at once (once)
    uint8_t later_acked = 0;        // later packets acknowledged while this one was not
    uint64_t sent_ms = 0, deadline_ms = 0;
    uint8_t data[kMaxDatagram] = {};
  };
  struct InSlot {
    uint32_t sn = 0;
    uint16_t length = 0;
    bool present = false;           // received (or recovered), and kept for FEC
    bool delivered = false;
    uint8_t data[kMaxDatagram] = {};
  };

  bool handle_syn_ack(const Datagram& d, uint64_t now_ms);
  void handle_ack(const Datagram& d, uint64_t now_ms);
  void handle_source(uint32_t sn, ConstByteView payload, uint64_t now_ms, bool recovered);
  void handle_fec(const Datagram& d, uint64_t now_ms);
  void deliver_in_order(uint64_t now_ms);
  void acknowledge_packet(OutSlot& slot, uint64_t now_ms, bool delayed);
  void on_loss(uint64_t now_ms);
  bool send_syn();
  bool send_ack_only(uint64_t now_ms, bool delayed);
  bool send_source(OutSlot& slot, uint64_t now_ms);
  bool send_fec(uint64_t now_ms);
  bool flush(uint64_t now_ms);   // sends queued stream bytes and lost packets while the windows allow
  // Writes the FEC header and the ACK vector (and ack of acks) of a datagram; `extra` flags (DATA, FEC, CWR, ACKDELAYED).
  bool write_ack_part(ByteView buffer, uint16_t extra, uint64_t* length);
  uint16_t advertised_window() const;
  uint32_t min_rto_ms() const { return version_ >= kVersion2 ? 300 : 500; }
  uint32_t rto_ms() const;
  uint32_t delayed_ack_ms() const;
  bool transmit(ConstByteView datagram, uint64_t now_ms);
  void fail() { state_ = State::Closed; }
  OutSlot& out_slot(uint32_t sn) { return out_[sn & (kRing - 1)]; }
  InSlot& in_slot(uint32_t sn) { return in_[sn & (kRing - 1)]; }

  allocators::IAllocator& allocator_;
  IDatagramOut& out_iface_;
  ConnectionConfig config_;
  State state_ = State::Idle;
  uint16_t version_ = kVersion1;
  uint16_t mtu_ = kMaxMtu;
  uint32_t syn_attempts_ = 0;
  uint64_t syn_sent_ms_ = 0;

  // sending
  uint32_t snd_una_ = 0;      // the oldest source packet not acknowledged (or given up)
  uint32_t snd_next_ = 0;     // the next source sequence number
  uint32_t coded_next_ = 0;   // the next coded sequence number
  uint32_t peer_window_ = 64;
  uint32_t cwnd_ = 4, ssthresh_ = 64, cwnd_count_ = 0;
  uint32_t recovery_sn_ = 0;  // losses before this packet are in the congestion event already handled
  bool in_recovery_ = false;
  bool send_cwr_ = false;
  uint32_t cwr_sn_ = 0;       // the packet that carried CWR (the CN of older ACKs is ignored)
  bool cwr_sent_ = false;
  uint32_t fec_count_ = 0;    // source packets sent since the last FEC packet
  uint8_t fec_index_ = 0;
  uint32_t aoa_sent_ = 0;     // the cumulative ACK last sent as ack of acks
  uint32_t aoa_countdown_ = 0;
  ByteBuffer stream_out_;     // reliable: bytes written and not yet put in packets
  uint64_t stream_out_at_ = 0;
  uint32_t srtt_ms_ = 0, rttvar_ms_ = 0;
  uint64_t last_sent_ms_ = 0, last_heard_ms_ = 0;

  // receiving
  uint32_t rcv_next_ = 0;     // the next source packet to deliver
  uint32_t rcv_high_ = 0;     // the highest seen (snSourceAck)
  uint32_t rcv_floor_ = 0;    // the ACK vector starts after this (the peer's ack of acks, or what was delivered long ago)
  bool cn_pending_ = false;   // report congestion until a CWR comes
  uint32_t unacked_received_ = 0;
  uint64_t ack_due_ms_ = 0;   // a delayed ACK is due (0: none)
  uint16_t window_sent_ = kReceiveWindow;   // the window last advertised
  uint32_t datagrams_unread_ = 0;
  uint64_t reorder_since_ms_ = 0;   // lossy: a gap has been waiting since
  bool gap_ = false;          // lossy: datagrams were skipped before the next one taken
  ByteBuffer stream_in_;      // reliable: bytes in order, not read
  uint64_t stream_read_ = 0;
  ByteBuffer datagrams_in_;   // lossy: [gap u8][length u16][bytes] records
  uint64_t datagrams_read_ = 0;

  Stats stats_;
  uint8_t scratch_[kMaxDatagram + 64] = {};
  OutSlot out_[kRing];
  InSlot in_[kRing];
};

}  // namespace network::remote::rdp::udp
