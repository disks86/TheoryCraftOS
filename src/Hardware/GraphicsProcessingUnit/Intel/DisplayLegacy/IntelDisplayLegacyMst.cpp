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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyMst.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPanelFitter.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr driver::RegisterField kTransClkSelPort{29, 3};   // TRANS_CLK_SEL 31:29: 0 none, port + 1 (section 12.8)

// Polynomial division of the first `bits` bits of `data` (most significant bit first) followed by `width` zero bits; `poly` includes
// the x^width term.
[[nodiscard]] uint32_t crc_bits(ConstByteView data, uint32_t bits, uint32_t width, uint32_t poly) {
  const uint32_t top = 1u << width;
  uint32_t remainder = 0;
  for (uint32_t i = 0; i < bits + width; ++i) {
    const uint32_t bit = i < bits ? (data[i / 8] >> (7 - i % 8)) & 1u : 0u;
    remainder = remainder << 1 | bit;
    remainder ^= (remainder & top) ? poly : 0u;
  }
  return remainder;
}

void keep_first(DisplayStatus* result, DisplayStatus s) {
  if (*result == DisplayStatus::Ok) *result = s;
}

[[nodiscard]] bool valid_lanes(uint32_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

}  // namespace

// --- Sideband messages

uint8_t sideband_header_crc4(ConstByteView data, uint32_t nibbles) {
  if (static_cast<uint64_t>(nibbles) > data.size() * 2) [[unlikely]] nibbles = static_cast<uint32_t>(data.size() * 2);
  return static_cast<uint8_t>(crc_bits(data, nibbles * 4, 4, 0x13));
}

uint8_t sideband_body_crc8(ConstByteView data) {
  return static_cast<uint8_t>(crc_bits(data, static_cast<uint32_t>(data.size() * 8), 8, 0x1D5));
}

bool encode_sideband_header(const SidebandHeader& h, ByteWriter& out) {
  if (h.lct == 0 || h.lct > 15 || h.lcr > 15 || h.body_bytes == 0 || h.body_bytes > 63 || h.sequence > 1) [[unlikely]] return false;
  for (uint32_t i = 0; i + 1 < h.lct; ++i) {
    if (h.rad[i] > 15) [[unlikely]] return false;
  }
  uint8_t bytes[3 + 7] = {};
  const uint32_t n = sideband_header_bytes(h.lct);
  bytes[0] = static_cast<uint8_t>(h.lct << 4 | h.lcr);
  for (uint32_t i = 0; i < h.lct / 2u; ++i) {
    const uint32_t hi = 2 * i, lo = 2 * i + 1;
    const uint8_t high = hi + 1 < h.lct ? h.rad[hi] : 0, low = lo + 1 < h.lct ? h.rad[lo] : 0;
    bytes[1 + i] = static_cast<uint8_t>(high << 4 | low);
  }
  bytes[n - 2] = static_cast<uint8_t>((h.broadcast ? 0x80 : 0) | (h.path_message ? 0x40 : 0) | h.body_bytes);
  bytes[n - 1] = static_cast<uint8_t>((h.start ? 0x80 : 0) | (h.end ? 0x40 : 0) | h.sequence << 4);
  bytes[n - 1] = static_cast<uint8_t>(bytes[n - 1] | sideband_header_crc4(ConstByteView(bytes, n), n * 2 - 1));
  out.bytes(ConstByteView(bytes, n));
  return out.ok();
}

bool decode_sideband_header(ConstByteView data, SidebandHeader* header, uint32_t* header_bytes) {
  if (data.size() == 0) [[unlikely]] return false;
  SidebandHeader h;
  h.lct = static_cast<uint8_t>(data[0] >> 4);
  h.lcr = static_cast<uint8_t>(data[0] & 0x0F);
  if (h.lct == 0) [[unlikely]] return false;
  const uint32_t n = sideband_header_bytes(h.lct);
  if (data.size() < n) [[unlikely]] return false;
  const ConstByteView bytes = data.first(n);
  if ((bytes[n - 1] & 0x0F) != sideband_header_crc4(bytes, n * 2 - 1)) [[unlikely]] return false;
  for (uint32_t i = 0; i + 1 < h.lct; ++i) {
    const uint8_t b = bytes[1 + i / 2];
    h.rad[i] = static_cast<uint8_t>(i % 2 == 0 ? b >> 4 : b & 0x0F);
  }
  h.broadcast = (bytes[n - 2] & 0x80) != 0;
  h.path_message = (bytes[n - 2] & 0x40) != 0;
  h.body_bytes = static_cast<uint8_t>(bytes[n - 2] & 0x3F);
  h.start = (bytes[n - 1] & 0x80) != 0;
  h.end = (bytes[n - 1] & 0x40) != 0;
  h.sequence = static_cast<uint8_t>((bytes[n - 1] >> 4) & 1);
  *header = h;
  if (header_bytes) *header_bytes = n;
  return true;
}

Optional<uint32_t> build_sideband_request(const SidebandHeader& path, ConstByteView body, ByteView out) {
  const uint64_t total = sideband_header_bytes(path.lct) + body.size() + 1;
  if (body.size() == 0 || body.size() > 62 || total > mst::kWindowBytes || total > out.size()) [[unlikely]] return {};
  SidebandHeader h = path;
  h.body_bytes = static_cast<uint8_t>(body.size() + 1);
  h.start = h.end = true;
  ByteWriter writer(out);
  if (!encode_sideband_header(h, writer)) [[unlikely]] return {};
  writer.bytes(body);
  writer.u8(sideband_body_crc8(body));
  if (!writer.ok()) [[unlikely]] return {};
  return static_cast<uint32_t>(total);
}

Optional<uint32_t> link_address_request_body(ByteView out) {
  if (out.size() < 1) [[unlikely]] return {};
  out[0] = mst::kRequestLinkAddress;
  return 1u;
}

Optional<uint32_t> allocate_payload_request_body(uint8_t port, uint8_t vcpi, uint16_t pbn, ByteView out) {
  if (port > 15 || vcpi == 0 || vcpi > 63) [[unlikely]] return {};
  ByteWriter writer(out);
  writer.u8(mst::kRequestAllocatePayload);
  writer.u8(static_cast<uint8_t>(port << 4));   // port 7:4, SDP stream count 3:0 (none)
  writer.u8(vcpi);
  writer.be16(pbn);
  if (!writer.ok()) [[unlikely]] return {};
  return 5u;
}

Optional<uint32_t> remote_i2c_read_request_body(uint8_t port, ArrayView<const MstI2cWrite> writes, uint8_t read_address,
                                                uint32_t read_bytes, ByteView out) {
  if (port > 15 || writes.size() > mst::kMaxI2cWrites || read_address > 0x7F || read_bytes == 0 || read_bytes > mst::kMaxI2cReadBytes) [[unlikely]] {
    return {};
  }
  ByteWriter writer(out);
  writer.u8(mst::kRequestRemoteI2cRead);
  writer.u8(static_cast<uint8_t>(port << 4 | writes.size()));
  for (const MstI2cWrite& w : writes) {
    if (w.address > 0x7F || w.bytes.size() == 0 || w.bytes.size() > 0xFF) [[unlikely]] return {};
    writer.u8(w.address);
    writer.u8(static_cast<uint8_t>(w.bytes.size()));
    writer.bytes(w.bytes);
    writer.u8(0x10);   // no stop: a repeated start follows; no delay
  }
  writer.u8(read_address);
  writer.u8(static_cast<uint8_t>(read_bytes));
  if (!writer.ok()) [[unlikely]] return {};
  return static_cast<uint32_t>(writer.position());
}

bool parse_remote_i2c_read_reply(ConstByteView data, MstRemoteI2cReply* reply) {
  ByteReader in(data);
  MstRemoteI2cReply r;
  r.port = static_cast<uint8_t>(in.u8() & 0x0F);
  const uint8_t count = in.u8();
  r.bytes = in.take(count);
  if (!in.ok()) [[unlikely]] return false;
  *reply = r;
  return true;
}

SidebandReplyAssembler::Step SidebandReplyAssembler::add(ConstByteView data) {
  SidebandHeader h;
  uint32_t n = 0;
  if (!decode_sideband_header(data, &h, &n) || h.body_bytes == 0 || data.size() - n < h.body_bytes) [[unlikely]] {
    reset();
    return Step::Bad;
  }
  const ConstByteView chunk = data.subview(n, h.body_bytes);
  const ConstByteView payload = chunk.first(h.body_bytes - 1u);
  const bool order_ok = started_ ? (!h.start && h.sequence == header_.sequence) : h.start;
  if (!order_ok || sideband_body_crc8(payload) != chunk[h.body_bytes - 1u] || payload.size() > mst::kMaxBodyBytes - size_) [[unlikely]] {
    reset();
    return Step::Bad;
  }
  if (!started_) header_ = h;
  ByteView(body_, mst::kMaxBodyBytes).subview(size_, payload.size()).copy_from(payload);
  size_ += static_cast<uint32_t>(payload.size());
  started_ = true;
  if (!h.end) return Step::More;
  started_ = false;
  return Step::Done;
}

bool parse_sideband_reply(ConstByteView body, SidebandReply* reply) {
  ByteReader in(body);
  const uint8_t first = in.u8();
  if (!in.ok()) [[unlikely]] return false;
  SidebandReply r;
  r.nak = (first & 0x80) != 0;
  r.request = static_cast<uint8_t>(first & 0x7F);
  if (r.nak) {
    (void)in.take(16);   // the GUID of the device that refused
    r.nak_reason = in.u8();
    r.nak_data = in.u8();
    if (!in.ok()) [[unlikely]] return false;
  } else {
    r.data = in.rest();
  }
  *reply = r;
  return true;
}

bool parse_allocate_payload_reply(ConstByteView data, MstAllocatePayloadReply* reply) {
  ByteReader in(data);
  MstAllocatePayloadReply r;
  r.port = static_cast<uint8_t>(in.u8() >> 4);
  r.vcpi = static_cast<uint8_t>(in.u8() & 0x7F);
  r.allocated_pbn = in.be16();
  if (!in.ok()) [[unlikely]] return false;
  *reply = r;
  return true;
}

bool parse_link_address_reply(ConstByteView data, MstLinkAddress* reply) {
  ByteReader in(data);
  MstLinkAddress r;
  if (!in.read_into(ByteView(r.guid, 16))) [[unlikely]] return false;
  r.port_count = static_cast<uint8_t>(in.u8() & 0x0F);
  if (!in.ok()) [[unlikely]] return false;
  for (uint32_t i = 0; i < r.port_count; ++i) {
    MstPort& p = r.ports[i];
    const uint8_t id = in.u8();
    p.input = (id & 0x80) != 0;
    p.peer = static_cast<MstPeer>((id >> 4) & 0x07);
    p.number = static_cast<uint8_t>(id & 0x0F);
    const uint8_t state = in.u8();
    p.message_capable = (state & 0x80) != 0;
    p.plugged = (state & 0x40) != 0;
    if (!p.input) {
      p.legacy_plugged = (state & 0x20) != 0;
      p.dpcd_revision = in.u8();
      (void)in.read_into(ByteView(p.peer_guid, 16));
      const uint8_t sdp = in.u8();
      p.sdp_streams = static_cast<uint8_t>(sdp >> 4);
      p.sdp_stream_sinks = static_cast<uint8_t>(sdp & 0x0F);
    }
    if (!in.ok()) [[unlikely]] return false;
  }
  *reply = r;
  return true;
}

DisplayStatus MstSidebandChannel::transact(const SidebandHeader& path, ConstByteView body, SidebandReply* reply) {
  if (body.size() == 0) [[unlikely]] return DisplayStatus::InvalidArgument;
  SidebandHeader h = path;
  h.sequence = sequence_;
  uint8_t message[mst::kWindowBytes] = {};
  const Optional<uint32_t> length = build_sideband_request(h, body, ByteView(message, sizeof(message)));
  if (!length.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  sequence_ ^= 1u;   // the next request uses the other number, whatever happens to this one
  if (!aux_.dpcd_write(mst::kDownRequest, ConstByteView(message, length.value()))) [[unlikely]] return DisplayStatus::LinkFailed;
  assembler_.reset();
  uint64_t waited = 0;
  for (;;) {
    uint8_t esi = 0;
    if (!aux_.dpcd_read(mst::kServiceIrqEsi0, ByteView(&esi, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
    if (esi & mst::kDownReplyReady) {
      uint8_t window[mst::kWindowBytes] = {};
      if (!aux_.dpcd_read(mst::kDownReply, ByteView(window, sizeof(window)))) [[unlikely]] return DisplayStatus::LinkFailed;
      const uint8_t ack = mst::kDownReplyReady;
      if (!aux_.dpcd_write(mst::kServiceIrqEsi0, ConstByteView(&ack, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
      const SidebandReplyAssembler::Step step = assembler_.add(ConstByteView(window, sizeof(window)));
      if (step == SidebandReplyAssembler::Step::Bad) [[unlikely]] return DisplayStatus::InvalidArgument;
      if (step == SidebandReplyAssembler::Step::Done) break;
      continue;   // the next transaction of the reply
    }
    if (waited >= mst::kReplyTimeoutUs) [[unlikely]] return DisplayStatus::Timeout;
    time_.delay_us(mst::kSinkPollUs);
    waited += mst::kSinkPollUs;
  }
  SidebandReply r;
  if (assembler_.header().sequence != h.sequence || !parse_sideband_reply(assembler_.body(), &r) || r.request != (body[0] & 0x7F)) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  *reply = r;
  return DisplayStatus::Ok;
}

// --- Bandwidth

uint32_t mst_pbn(uint32_t clock_khz, uint32_t bits_per_pixel) {
  // kHz * bpp / 8 bytes per ms, in units of 54/64 MB/s, times 1.006.
  const uint64_t numerator = uint64_t{clock_khz} * bits_per_pixel * 64 * 1006;
  constexpr uint64_t kDenominator = uint64_t{8} * 54 * 1000 * 1000;
  const uint64_t pbn = (numerator + kDenominator - 1) / kDenominator;
  return pbn > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(pbn);
}

uint32_t mst_pbn_per_slot(uint32_t rate_khz, uint32_t lanes) { return static_cast<uint32_t>(uint64_t{rate_khz} * lanes / 54000); }

Optional<uint32_t> mst_slots(uint32_t pbn, uint32_t rate_khz, uint32_t lanes) {
  const uint32_t per_slot = mst_pbn_per_slot(rate_khz, lanes);
  if (per_slot == 0 || pbn == 0) [[unlikely]] return {};
  const uint64_t slots = (uint64_t{pbn} + per_slot - 1) / per_slot;
  if (slots >= mst::kSlotsPerMtp) [[unlikely]] return {};
  return static_cast<uint32_t>(slots);
}

// --- The port

IntelDisplayLegacyDdiMst::IntelDisplayLegacyDdiMst(const DisplayIo& io, IDpcdAux& aux, const Dpcd::Capabilities& caps, const DpLinkConfig& link,
                                                   const DdiDpSettings& settings)
    : io_(io), aux_(aux), caps_(caps), link_(link), settings_(settings), port_(io), channel_(aux, io.time()) {
  settings_.mst = true;
  settings_.enhanced_framing = true;
  settings_.lanes = link.lanes;
}

IntelDisplayLegacyDdiMst::Stream* IntelDisplayLegacyDdiMst::find(uint8_t transcoder) {
  for (uint32_t i = 0; i < count_; ++i) {
    if (streams_[i].transcoder == transcoder) return &streams_[i];
  }
  return nullptr;
}

const IntelDisplayLegacyDdiMst::Stream* IntelDisplayLegacyDdiMst::find(uint8_t transcoder) const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (streams_[i].transcoder == transcoder) return &streams_[i];
  }
  return nullptr;
}

uint32_t IntelDisplayLegacyDdiMst::start_of(uint32_t index) const {
  uint32_t start = 1;
  for (uint32_t i = 0; i < index && i < count_; ++i) start += streams_[i].slots;
  return start;
}

uint32_t IntelDisplayLegacyDdiMst::used_slots() const { return start_of(count_) - 1; }

Optional<uint32_t> IntelDisplayLegacyDdiMst::start_slot(uint8_t transcoder) const {
  for (uint32_t i = 0; i < count_; ++i) {
    if (streams_[i].transcoder == transcoder) return start_of(i);
  }
  return {};
}

uint32_t IntelDisplayLegacyDdiMst::status_streams() const {
  const uint32_t v = io_.read(reg::kDpTpStatus, settings_.port);
  const uint32_t mask = io_.platform() == Platform::Haswell ? 0x3u : 0x7u;   // bit 18 is not part of the field on Haswell
  return (v >> reg::kDpTpStatusStreamsEnabledMask.shift) & mask;
}

uint32_t IntelDisplayLegacyDdiMst::status_payload_mapping(uint32_t vc) const {
  if (vc > 2) [[unlikely]] return 0;
  return (io_.read(reg::kDpTpStatus, settings_.port) >> (4 * vc)) & 0x3u;
}

DisplayStatus IntelDisplayLegacyDdiMst::set_mst_mode(bool on) {
  const uint8_t value = on ? static_cast<uint8_t>(mst::kMstEnable | mst::kUpstreamIsSource) : uint8_t{0};
  if (!on) probed_ = false;
  return aux_.dpcd_write(mst::kMstmCtrl, ConstByteView(&value, 1)) ? DisplayStatus::Ok : DisplayStatus::LinkFailed;
}

DisplayStatus IntelDisplayLegacyDdiMst::link_address(MstLinkAddress* topology) {
  if (!probed_) [[unlikely]] return DisplayStatus::WrongState;
  uint8_t body[1] = {mst::kRequestLinkAddress};
  SidebandReply reply;
  const DisplayStatus status = channel_.transact(SidebandHeader{}, ConstByteView(body, 1), &reply);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  MstLinkAddress parsed;
  if (reply.nak || !parse_link_address_reply(reply.data, &parsed)) [[unlikely]] return DisplayStatus::LinkFailed;
  if (topology) *topology = parsed;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDdiMst::remote_i2c_read(uint8_t port, ArrayView<const MstI2cWrite> writes, uint8_t read_address,
                                                        ByteView out) {
  if (!probed_) [[unlikely]] return DisplayStatus::WrongState;
  uint8_t body[mst::kWindowBytes] = {};
  const Optional<uint32_t> length =
      remote_i2c_read_request_body(port, writes, read_address, static_cast<uint32_t>(out.size() < 0x100 ? out.size() : 0x100),
                                   ByteView(body, sizeof(body)));
  if (!length.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  SidebandReply reply;
  const DisplayStatus status = channel_.transact(SidebandHeader{}, ConstByteView(body, length.value()), &reply);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  if (reply.nak) return DisplayStatus::NotAvailable;   // nothing acknowledged on that bus (no monitor, or no EDID)
  MstRemoteI2cReply parsed;
  if (!parse_remote_i2c_read_reply(reply.data, &parsed) || parsed.port != port || parsed.bytes.size() != out.size()) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  out.copy_from(parsed.bytes);
  return DisplayStatus::Ok;
}

bool IntelDisplayLegacyMstRemoteI2c::transfer(ArrayView<Message> messages) {
  // Up to three writes, then exactly one read: the shape of REMOTE_I2C_READ (the EDID reader's offset, segment pointer and read).
  status_ = DisplayStatus::InvalidArgument;
  if (messages.size() < 1 || messages.size() > mst::kMaxI2cWrites + 1) [[unlikely]] return false;
  const Message& read = messages[messages.size() - 1];
  if (!read.read || read.data.size() == 0 || read.data.size() > mst::kMaxI2cReadBytes) [[unlikely]] return false;
  MstI2cWrite writes[mst::kMaxI2cWrites];
  const uint32_t write_count = static_cast<uint32_t>(messages.size() - 1);
  for (uint32_t i = 0; i < write_count; ++i) {
    if (messages[i].read) [[unlikely]] return false;
    writes[i].address = messages[i].address;
    writes[i].bytes = ConstByteView(messages[i].data.data(), messages[i].data.size());
  }
  status_ = mst_.remote_i2c_read(port_, ArrayView<const MstI2cWrite>(writes, write_count), read.address, read.data);
  return status_ == DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDdiMst::wait_sink(uint8_t bits) {
  for (uint64_t waited = 0;; waited += mst::kSinkPollUs) {
    uint8_t status = 0;
    if (!aux_.dpcd_read(mst::kPayloadTableUpdateStatus, ByteView(&status, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
    if ((status & bits) == bits) return DisplayStatus::Ok;
    if (waited >= mst::kSinkTimeoutUs) [[unlikely]] return DisplayStatus::Timeout;
    io_.delay_us(mst::kSinkPollUs);
  }
}

DisplayStatus IntelDisplayLegacyDdiMst::write_payload_table(uint8_t vcpi, uint32_t start, uint32_t slots) {
  const uint8_t clear = mst::kTableUpdated;
  if (!aux_.dpcd_write(mst::kPayloadTableUpdateStatus, ConstByteView(&clear, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  const uint8_t entry[3] = {vcpi, static_cast<uint8_t>(start), static_cast<uint8_t>(slots)};
  if (!aux_.dpcd_write(mst::kPayloadAllocateSet, ConstByteView(entry, 3))) [[unlikely]] return DisplayStatus::LinkFailed;
  return wait_sink(mst::kTableUpdated);
}

// ACT sent within 1 ms of the payload change; when it does not come, one more ACT forced through DP_TP_CTL (section 12.24).
DisplayStatus IntelDisplayLegacyDdiMst::trigger_act() {
  const uint8_t port = settings_.port;
  if (io_.wait(reg::kDpTpStatus, reg::kDpTpStatusActSent, reg::kDpTpStatusActSent, mst::kActSentTimeoutUs, 10, port)) return DisplayStatus::Ok;
  io_.write(reg::kDpTpStatus, reg::kDpTpStatusActSent, port);
  io_.modify(reg::kDpTpCtl, 0, reg::kDpTpCtlForceAct, port);
  const bool sent = io_.wait(reg::kDpTpStatus, reg::kDpTpStatusActSent, reg::kDpTpStatusActSent, mst::kActSentTimeoutUs, 10, port);
  io_.modify(reg::kDpTpCtl, reg::kDpTpCtlForceAct, 0, port);
  return sent ? DisplayStatus::Ok : DisplayStatus::Timeout;
}

DisplayStatus IntelDisplayLegacyDdiMst::allocate_payload(const Stream& s, uint16_t pbn) {
  uint8_t body[8] = {};
  const Optional<uint32_t> n = allocate_payload_request_body(s.branch_port, s.vcpi, pbn, ByteView(body, sizeof(body)));
  if (!n.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  SidebandHeader path;   // the first branch device
  SidebandReply reply;
  const DisplayStatus status = channel_.transact(path, ConstByteView(body, n.value()), &reply);
  if (status != DisplayStatus::Ok) [[unlikely]] return status;
  MstAllocatePayloadReply ack;
  if (reply.nak || !parse_allocate_payload_reply(reply.data, &ack) || ack.port != s.branch_port || ack.vcpi != s.vcpi ||
      ack.allocated_pbn < pbn) [[unlikely]] {
    return DisplayStatus::LinkFailed;
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDdiMst::probe(MstLinkAddress* topology) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (settings_.port < kPortB || settings_.port > kPortD || !valid_lanes(link_.lanes)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (count_ != 0) [[unlikely]] return DisplayStatus::WrongState;
  uint8_t cap = 0;
  if (!aux_.dpcd_read(mst::kMstmCap, ByteView(&cap, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  if (!(cap & mst::kMstCap)) return DisplayStatus::NotAvailable;   // an SST sink: an ordinary outcome
  const uint8_t d0 = Dpcd::kPowerD0;
  if (!aux_.dpcd_write(Dpcd::kSetPower, ConstByteView(&d0, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
  DisplayStatus status = set_mst_mode(true);
  if (status == DisplayStatus::Ok) status = write_payload_table(0, 0, mst::kSlotsPerMtp - 1);   // clear the whole table
  if (status == DisplayStatus::Ok) {
    uint8_t body[1] = {mst::kRequestLinkAddress};
    SidebandReply reply;
    status = channel_.transact(SidebandHeader{}, ConstByteView(body, 1), &reply);
    MstLinkAddress parsed;
    if (status == DisplayStatus::Ok && (reply.nak || !parse_link_address_reply(reply.data, &parsed))) [[unlikely]] status = DisplayStatus::LinkFailed;
    if (status == DisplayStatus::Ok && topology) *topology = parsed;
  }
  if (status != DisplayStatus::Ok) [[unlikely]] (void)set_mst_mode(false);
  probed_ = status == DisplayStatus::Ok;
  return status;
}

DisplayStatus IntelDisplayLegacyDdiMst::stop() {
  if (count_ != 0) [[unlikely]] return DisplayStatus::WrongState;
  return set_mst_mode(false);
}

DisplayStatus IntelDisplayLegacyDdiMst::stream_pre_enable(const EncoderContext& c, uint8_t branch_port, uint32_t pbn, uint32_t slots) {
  if (!is_ddi(io_.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint8_t t = c.transcoder;
  const Optional<uint32_t> msa = trans_msa_misc(c.bpc, false);
  const Optional<uint32_t> needed = mst_slots(pbn, link_.rate_khz, link_.lanes);
  if (t == kTranscoderEdp || t != c.pipe || t >= io_.map().pipes() || branch_port > 15 || slots == 0 || pbn > 0xFFFF || !msa.has_value() ||
      settings_.port < kPortB || settings_.port > kPortD || !needed.has_value() || needed.value() != slots) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  if (find(t) || count_ >= mst::kMaxStreams || slots > mst::kSlotsPerMtp - 1 - used_slots()) [[unlikely]] return DisplayStatus::WrongState;
  const bool first = count_ == 0;
  // Step 1: the first stream brings the port up, in MST mode from the start of training.
  if (first && !port_.ready()) {
    const uint8_t d0 = Dpcd::kPowerD0;
    if (!aux_.dpcd_write(Dpcd::kSetPower, ConstByteView(&d0, 1))) [[unlikely]] return DisplayStatus::LinkFailed;
    if (const DisplayStatus m = set_mst_mode(true); m != DisplayStatus::Ok) [[unlikely]] return m;
    DdiDpSettings s = settings_;
    s.transcoder = t;
    s.pipe = c.pipe;
    s.bpc = c.bpc;
    if (const DisplayStatus up = port_.pre_enable(aux_, caps_, link_, s, DpPanel{}); up != DisplayStatus::Ok) [[unlikely]] return up;
  }
  // Step 2: part 1, the slots in the sink's payload table after the streams already there.
  Stream stream;
  stream.transcoder = t;
  stream.pipe = c.pipe;
  stream.vcpi = static_cast<uint8_t>(t + 1);
  stream.branch_port = branch_port;
  stream.pbn = static_cast<uint16_t>(pbn);
  stream.slots = static_cast<uint8_t>(slots);
  stream.bpc = c.bpc;
  stream.hsync_high = c.mode.hsync_positive;
  stream.vsync_high = c.mode.vsync_positive;
  if (const DisplayStatus part1 = write_payload_table(stream.vcpi, start_of(count_), slots); part1 != DisplayStatus::Ok) [[unlikely]] {
    if (first) (void)port_.disable_port(&aux_);
    return part1;
  }
  // Step 3: the transcoder's clock; the mode set writes its timing and M/N next.
  io_.write(reg::kTransClkSel, kTransClkSelPort.place(settings_.port + 1u), t);
  io_.write(reg::kTransMsaMisc, msa.value(), t);
  streams_[count_++] = stream;
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDdiMst::stream_enable(const EncoderContext& c) {
  Stream* s = find(c.transcoder);
  if (!s || s->function_on) [[unlikely]] return DisplayStatus::WrongState;
  DdiFunction f;
  f.port = settings_.port;
  f.mode = DdiMode::DpMst;
  f.bpc = s->bpc;
  f.hsync_high = s->hsync_high;
  f.vsync_high = s->vsync_high;
  f.lanes = link_.lanes;
  const Optional<uint32_t> func = trans_ddi_func_ctl(s->transcoder, f);
  if (!func.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Step 4.
  io_.write(reg::kTransDdiFuncCtl, func.value(), s->transcoder);
  s->function_on = true;
  io_.write(reg::kDpTpStatus, reg::kDpTpStatusActSent, settings_.port);   // write 1 to clear
  io_.write(reg::kTransDdiFuncCtl, func.value() | reg::kTransDdiDpVcPayloadAlloc, s->transcoder);
  DisplayStatus status = trigger_act();
  if (status == DisplayStatus::Ok) status = wait_sink(mst::kActHandled);
  if (status == DisplayStatus::Ok) status = allocate_payload(*s, s->pbn);   // part 2
  if (status == DisplayStatus::Ok) {
    s->allocated = true;
    io_.modify(reg::kTransconf, 0, reg::kTransconfEnable, s->transcoder);
    return DisplayStatus::Ok;
  }
  (void)stream_disable(c);
  return status;
}

void IntelDisplayLegacyDdiMst::remove(uint32_t index) {
  for (uint32_t i = index; i + 1 < count_; ++i) streams_[i] = streams_[i + 1];
  --count_;
  streams_[count_] = Stream{};
}

DisplayStatus IntelDisplayLegacyDdiMst::stream_disable(const EncoderContext& c) {
  uint32_t index = count_;
  for (uint32_t i = 0; i < count_; ++i) {
    if (streams_[i].transcoder == c.transcoder) index = i;
  }
  if (index == count_) return DisplayStatus::Ok;
  Stream& s = streams_[index];
  const uint8_t t = s.transcoder;
  DisplayStatus result = ddi_transcoder_off(io_, t);
  if (s.allocated) {
    keep_first(&result, allocate_payload(s, 0));   // part 1 of the removal
    s.allocated = false;
  }
  if (s.function_on) {
    io_.write(reg::kDpTpStatus, reg::kDpTpStatusActSent, settings_.port);
    io_.modify(reg::kTransDdiFuncCtl, reg::kTransDdiDpVcPayloadAlloc, 0, t);
    keep_first(&result, trigger_act());
  }
  keep_first(&result, write_payload_table(s.vcpi, start_of(index), 0));   // part 2: the sink moves the later payloads down
  io_.modify(reg::kTransDdiFuncCtl, reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.mask() | reg::kTransDdiDpVcPayloadAlloc, 0, t);
  keep_first(&result, disable_panel_fitter(io_, s.pipe));
  io_.write(reg::kTransClkSel, reg::kTransClkSelDisabled, t);
  remove(index);
  if (count_ == 0 && port_.ready()) keep_first(&result, port_.disable_port(&aux_));
  return result;
}

// --- The encoder

Optional<uint32_t> IntelDisplayLegacyDdiMstEncoder::dp_mst_slots(const DisplayMode& mode, uint32_t bpc) const {
  return mst_slots(mst_pbn(mode.clock_khz, bpc * 3), mst_.link().rate_khz, mst_.link().lanes);
}

DisplayStatus IntelDisplayLegacyDdiMstEncoder::pre_enable(const EncoderContext& context) {
  const uint32_t pbn = mst_pbn(context.mode.clock_khz, context.bpc * 3);
  const Optional<uint32_t> slots = mst_slots(pbn, mst_.link().rate_khz, mst_.link().lanes);
  if (!slots.has_value()) [[unlikely]] return DisplayStatus::InvalidArgument;
  return mst_.stream_pre_enable(context, branch_port_, pbn, slots.value());
}

}  // namespace hardware::intel_display_legacy
