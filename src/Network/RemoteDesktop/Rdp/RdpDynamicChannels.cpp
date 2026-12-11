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

#include "Network/RemoteDesktop/Rdp/RdpDynamicChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpMultitransport.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {

// The header byte: cbId (the size of the ChannelId field) in bits 0-1, Sp (the priority, or the size of a Length field) in 2-3, Cmd above.
constexpr uint8_t header_byte(uint8_t command, uint8_t sp, uint8_t cb_id) { return static_cast<uint8_t>((command << 4) | ((sp & 3) << 2) | (cb_id & 3)); }

// A ChannelId or Length field of the size code gives (0: 1 byte, 1: 2, 2: 4; 3 is not valid).
bool read_sized(ByteReader& r, uint8_t code, uint32_t* out) {
  switch (code) {
    case 0: *out = r.u8(); break;
    case 1: *out = r.le16(); break;
    case 2: *out = r.le32(); break;
    default: return false;
  }
  return r.ok();
}

uint8_t size_code(uint32_t value) { return value <= 0xFF ? 0 : value <= 0xFFFF ? 1 : 2; }

bool put_sized(ByteBuffer* out, uint8_t code, uint32_t value) {
  switch (code) {
    case 0: return out->put8(static_cast<uint8_t>(value));
    case 1: return out->put16(value);
    default: return out->put32(value);
  }
}

constexpr uint16_t kSoftSyncTcpFlushed = 0x0001, kSoftSyncChannelListPresent = 0x0002;
constexpr uint32_t kTunnelUdpFecR = 0x00000001, kTunnelUdpFecL = 0x00000003;

}  // namespace

DynamicChannels::DynamicChannels(allocators::IAllocator& allocator, IChannelHost& host)
    : allocator_(allocator), host_(host), decompressor_(allocator, Rdp8Decompressor::kLiteHistorySize), channels_(allocator), scratch_(allocator) {}

DynamicChannels::~DynamicChannels() { close_all(); }

bool DynamicChannels::initialize() { return decompressor_.initialize(); }

bool DynamicChannels::add_listener(StringView name, IDynamicChannelListener& listener) {
  if (name.empty() || name.size() >= sizeof(Listener::name) || listener_count_ >= kMaxListeners) [[unlikely]] return false;
  for (uint32_t i = 0; i < listener_count_; ++i)
    if (StringView(listeners_[i].name, listeners_[i].length).equals(name)) [[unlikely]] return false;
  Listener& l = listeners_[listener_count_++];
  for (uint64_t i = 0; i < name.size(); ++i) l.name[i] = name[i];
  l.length = static_cast<uint32_t>(name.size());
  l.listener = &listener;
  return true;
}

DynamicChannels::Channel* DynamicChannels::find(uint32_t id) {
  for (UniquePointer<Channel>& c : channels_)
    if (c->id == id && !c->closed) return c.get();
  return nullptr;
}

const DynamicChannels::Channel* DynamicChannels::find(uint32_t id) const {
  for (const UniquePointer<Channel>& c : channels_)
    if (c->id == id && !c->closed) return c.get();
  return nullptr;
}

bool DynamicChannels::is_open(uint32_t channel_id) const { return find(channel_id) != nullptr; }

StringView DynamicChannels::channel_name_of(uint32_t channel_id) const {
  const Channel* c = find(channel_id);
  return c ? StringView(listeners_[c->listener].name, listeners_[c->listener].length) : StringView();
}

uint8_t DynamicChannels::priority_of(uint32_t channel_id) const {
  const Channel* c = find(channel_id);
  return c ? c->priority : 0;
}

void DynamicChannels::drop(uint32_t id) {
  for (uint64_t i = 0; i < channels_.count(); ++i)
    if (channels_[i]->id == id && !channels_[i]->closed) {
      if (channels_[i].get() == delivering_) {   // (the listener closed it from inside dvc_message(): deliver() forgets it afterwards)
        channels_[i]->closed = true;
        return;
      }
      (void)channels_.remove_at(i);
      return;
    }
}

void DynamicChannels::close_all() {
  for (;;) {
    Channel* open = nullptr;
    for (UniquePointer<Channel>& c : channels_)
      if (!c->closed) {
        open = c.get();
        break;
      }
    if (!open) return;
    const uint32_t id = open->id;
    IDynamicChannelListener* listener = listeners_[open->listener].listener;
    drop(id);
    listener->dvc_closed(*this, id);
  }
}

bool DynamicChannels::protocol_error(const char* why) { return host_.channel_fail(SessionError::Protocol, why); }

bool DynamicChannels::send_pdu(ConstByteView pdu, uint8_t tunnel) {
  if (tunnel && tunnels_ && tunnels_->dvc_tunnel_ready(tunnel)) return tunnels_->dvc_tunnel_send(tunnel, pdu);
  if (!static_id_) return true;   // (the server refused drdynvc: nothing goes out)
  return host_.send_channel(static_id_, pdu);
}

bool DynamicChannels::tunnel_message(uint32_t tunnel_type, ConstByteView pdu) {
  lossy_input_ = tunnel_type == kTunnelUdpFecL;
  const bool ok = channel_message(pdu);
  lossy_input_ = false;
  return ok;
}

void DynamicChannels::tunnel_closed(uint32_t tunnel_type) {
  for (UniquePointer<Channel>& c : channels_)
    if (c->tunnel == tunnel_type) c->tunnel = 0;
}

uint32_t DynamicChannels::tunnel_of(uint32_t channel_id) const {
  const Channel* c = find(channel_id);
  return c ? c->tunnel : 0;
}

bool DynamicChannels::channel_message(ConstByteView message) {
  ByteReader r(message);
  const uint8_t header = r.u8();
  if (!r.ok()) [[unlikely]] return protocol_error("an empty dynamic channel PDU");
  const uint8_t command = header >> 4;
  if (command != kCapabilities && version_ == 0) [[unlikely]] return protocol_error("a dynamic channel PDU before the capabilities");
  switch (command) {
    case kCapabilities: return handle_capabilities(message);
    case kCreate: return handle_create(header, r.rest());
    case kDataFirst:
    case kData:
    case kDataFirstCompressed:
    case kDataCompressed: return handle_data(command, header, r.rest());
    case kClose: return handle_close(header, r.rest());
    case kSoftSyncRequest: return handle_soft_sync(message);
    default: return protocol_error("an unknown dynamic channel PDU");
  }
}

bool DynamicChannels::handle_capabilities(ConstByteView pdu) {
  // DYNVC_CAPS_VERSION1/2/3 (2.2.1.1): the header, Pad, Version, and from version 2 PriorityCharge0..3.
  ByteReader r(pdu);
  r.u8();
  r.u8();
  const uint16_t version = r.le16();
  if (!r.ok() || version == 0) [[unlikely]] return protocol_error("the dynamic channel capabilities are not valid");
  uint16_t charges[4] = {};
  if (version >= 2) {
    for (uint16_t& c : charges) c = r.le16();
    if (!r.ok()) [[unlikely]] return protocol_error("the dynamic channel capabilities are cut short");
  }
  version_ = version < kVersion ? version : kVersion;
  for (uint32_t i = 0; i < 4; ++i) charges_[i] = charges[i];
  // DYNVC_CAPS_RSP (2.2.1.2): the version this end will speak.
  ByteBuffer reply(allocator_);
  if (!reply.put8(header_byte(kCapabilities, 0, 0)) || !reply.put8(0) || !reply.put16(version_)) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  return send_pdu(reply.view());
}

bool DynamicChannels::handle_create(uint8_t header, ConstByteView body) {
  // DYNVC_CREATE_REQ (2.2.2.1): ChannelId, then ChannelName (ANSI, terminated by a zero).
  ByteReader r(body);
  uint32_t id = 0;
  if (!read_sized(r, header & 3, &id)) [[unlikely]] return protocol_error("a dynamic channel Create Request that is not valid");
  const ConstByteView rest = r.rest();
  uint64_t length = 0;
  while (length < rest.size() && rest[length] != 0) ++length;
  if (length == rest.size()) [[unlikely]] return protocol_error("a dynamic channel name without its end");
  const StringView name(rest.first(length));
  uint32_t status = kCreationFailed;
  uint32_t listener = kMaxListeners;
  for (uint32_t i = 0; i < listener_count_; ++i)
    if (StringView(listeners_[i].name, listeners_[i].length).equals(name)) listener = i;
  // A known name opens (unless the id is in use, or too many are open, or the listener says no); every other one is refused.
  if (listener < kMaxListeners && !find(id) && channels_.count() < kMaxChannels) {
    UniquePointer<Channel> channel = UniquePointer<Channel>::make(allocator_, allocator_);
    if (!channel || !channels_.push_back(util::move(channel))) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    Channel& c = *channels_[channels_.count() - 1];
    c.id = id;
    c.listener = listener;
    c.priority = (header >> 2) & 3;
    // (the listener hears of it before the response goes, and so must not send from dvc_opened())
    if (listeners_[listener].listener->dvc_opened(*this, id)) status = 0;
    else (void)channels_.remove_at(channels_.count() - 1);
  }
  // DYNVC_CREATE_RSP (2.2.2.2): the ChannelId as it came, and the CreationStatus.
  const uint8_t code = header & 3;
  ByteBuffer reply(allocator_);
  if (!reply.put8(header_byte(kCreate, 0, code)) || !put_sized(&reply, code, id) || !reply.put32(status)) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (!send_pdu(reply.view())) return false;
  return status != 0 || listeners_[listener].listener->dvc_created(*this, id);
}

bool DynamicChannels::handle_data(uint8_t command, uint8_t header, ConstByteView body) {
  // DYNVC_DATA_FIRST (2.2.3.1): ChannelId, Length (Sp gives its size), Data. DYNVC_DATA (2.2.3.2): ChannelId, Data. The compressed forms
  // (2.2.3.3, 2.2.3.4, version 3) carry their Data as one RDP 8.0 Lite bulk-encoded block.
  ByteReader r(body);
  uint32_t id = 0, length = 0;
  const bool first = command == kDataFirst || command == kDataFirstCompressed;
  const bool compressed = command == kDataFirstCompressed || command == kDataCompressed;
  if (!read_sized(r, header & 3, &id) || (first && !read_sized(r, (header >> 2) & 3, &length))) [[unlikely]]
    return protocol_error("a dynamic channel data PDU that is not valid");
  if (compressed && version_ < 3) [[unlikely]] return protocol_error("compressed dynamic channel data in a version that has none");
  ConstByteView data = r.rest();
  if (compressed) {
    // (decompressed whatever channel it is for: the history is the connection's, and must see every block)
    scratch_.clear();
    const Rdp8Status status = data.size() > 0 && (data[0] == Rdp8Decompressor::kSegmentedSingle || data[0] == Rdp8Decompressor::kSegmentedMultipart)
                                  ? decompressor_.decompress_segmented(data, &scratch_, Rdp8Decompressor::kMaxSegmentOutput)
                                  : decompressor_.decompress_bulk(data, &scratch_);
    if (status == Rdp8Status::OutOfMemory) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    if (status != Rdp8Status::Ok) [[unlikely]] return protocol_error("compressed dynamic channel data that cannot be decompressed");
    data = scratch_.view();
  }
  Channel* channel = find(id);
  if (!channel) return true;   // (a channel this end closed, whose data was on its way: dropped)
  if (first) {
    if (channel->in_message && lossy_input_) channel->in_message = false;   // (the rest of the last one was lost on the lossy tunnel)
    if (channel->in_message) [[unlikely]] return protocol_error("a dynamic channel message inside another");
    if (length > kMaxMessage) [[unlikely]] return protocol_error("a dynamic channel message that is too large");
    if (data.size() > length) [[unlikely]] return protocol_error("a dynamic channel message longer than it said");
    if (data.size() == length) return deliver(*channel, data);
    channel->incoming.clear();
    if (!channel->incoming.reserve_more(length) || !channel->incoming.append(data)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
    channel->in_message = true;
    channel->expected = length;
    return true;
  }
  if (!channel->in_message) return deliver(*channel, data);   // a whole message in one PDU
  if (data.size() > channel->expected - channel->incoming.size() && lossy_input_) {   // (pieces of two messages: some were lost)
    channel->in_message = false;
    channel->incoming.clear();
    return true;
  }
  if (data.size() > channel->expected - channel->incoming.size()) [[unlikely]] return protocol_error("a dynamic channel message longer than it said");
  if (!channel->incoming.append(data)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (channel->incoming.size() < channel->expected) return true;
  channel->in_message = false;
  const bool ok = deliver(*channel, channel->incoming.view());
  if (Channel* still = find(id)) still->incoming.clear();
  return ok;
}

bool DynamicChannels::deliver(Channel& channel, ConstByteView message) {
  IDynamicChannelListener* listener = listeners_[channel.listener].listener;
  Channel* const outer = delivering_;
  delivering_ = &channel;
  const bool ok = listener->dvc_message(*this, channel.id, message);
  delivering_ = outer;
  if (channel.closed) {   // (closed by the listener meanwhile)
    for (uint64_t i = 0; i < channels_.count(); ++i)
      if (channels_[i].get() == &channel) {
        (void)channels_.remove_at(i);
        break;
      }
  }
  return ok;
}

bool DynamicChannels::handle_close(uint8_t header, ConstByteView body) {
  // DYNVC_CLOSE (2.2.4): ChannelId. The server closes a channel; this end answers with the same PDU.
  ByteReader r(body);
  uint32_t id = 0;
  if (!read_sized(r, header & 3, &id)) [[unlikely]] return protocol_error("a dynamic channel Close that is not valid");
  Channel* channel = find(id);
  if (!channel) return true;   // (the answer to this end's own Close, or a channel that never opened)
  const uint8_t code = header & 3;
  ByteBuffer reply(allocator_);
  if (!reply.put8(header_byte(kClose, 0, code)) || !put_sized(&reply, code, id)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  IDynamicChannelListener* listener = listeners_[channel->listener].listener;
  drop(id);
  listener->dvc_closed(*this, id);
  return send_pdu(reply.view());
}

bool DynamicChannels::close(uint32_t channel_id) {
  Channel* channel = find(channel_id);
  if (!channel) return true;
  const uint8_t code = size_code(channel_id);
  ByteBuffer pdu(allocator_);
  if (!pdu.put8(header_byte(kClose, 0, code)) || !put_sized(&pdu, code, channel_id)) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  IDynamicChannelListener* listener = listeners_[channel->listener].listener;
  drop(channel_id);
  listener->dvc_closed(*this, channel_id);
  return send_pdu(pdu.view());
}

bool DynamicChannels::handle_soft_sync(ConstByteView pdu) {
  // DYNVC_SOFT_SYNC_REQUEST (2.2.5.1): the header, Pad, Length (of the whole PDU), Flags, NumberOfTunnels, and with
  // SOFT_SYNC_CHANNEL_LIST_PRESENT a DYNVC_SOFT_SYNC_CHANNEL_LIST per tunnel (TunnelType, NumberOfDVCs, the ids).
  if (version_ < 3) [[unlikely]] return protocol_error("a Soft-Sync Request in a version that has none");
  ByteReader r(pdu);
  r.u8();
  r.u8();
  const uint32_t length = r.le32();
  const uint16_t flags = r.le16();
  const uint16_t tunnels = r.le16();
  if (!r.ok() || length != pdu.size() || !(flags & kSoftSyncTcpFlushed)) [[unlikely]] return protocol_error("a Soft-Sync Request that is not valid");
  // The tunnels listed that are ready are switched to (each once), and their channels with them.
  uint32_t switched[2] = {};
  uint32_t switched_count = 0;
  if (flags & kSoftSyncChannelListPresent) {
    for (uint16_t t = 0; t < tunnels; ++t) {
      const uint32_t type = r.le32();
      const uint16_t count = r.le16();
      const ConstByteView ids = r.take(uint64_t{count} * 4);
      if (!r.ok() || (type != kTunnelUdpFecR && type != kTunnelUdpFecL)) [[unlikely]] return protocol_error("a Soft-Sync Request that is not valid");
      if (!tunnels_ || !tunnels_->dvc_tunnel_ready(type)) continue;
      bool listed = false;
      for (uint32_t i = 0; i < switched_count; ++i) listed |= switched[i] == type;
      if (!listed && switched_count < 2) switched[switched_count++] = type;
      ByteReader id_reader(ids);
      while (!id_reader.at_end()) {
        if (Channel* c = find(id_reader.le32())) c->tunnel = static_cast<uint8_t>(type);
      }
    }
  } else if (tunnels != 0) [[unlikely]] {
    return protocol_error("a Soft-Sync Request that is not valid");
  }
  if (!r.at_end()) [[unlikely]] return protocol_error("a Soft-Sync Request that is not valid");
  // DYNVC_SOFT_SYNC_RESPONSE (2.2.5.2): the tunnels switched to; after it the channels' data goes there (3.1.5.1.2), and what came on them
  // may be read.
  ByteBuffer reply(allocator_);
  bool ok = reply.put8(header_byte(kSoftSyncResponse, 0, 0)) && reply.put8(0) && reply.put32(switched_count);
  for (uint32_t i = 0; i < switched_count; ++i) ok = ok && reply.put32(switched[i]);
  if (!ok) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (!send_pdu(reply.view())) return false;
  for (uint32_t i = 0; i < switched_count; ++i) tunnels_->dvc_tunnel_switched(switched[i]);
  return true;
}

bool DynamicChannels::send(uint32_t channel_id, ConstByteView message) {
  if (!find(channel_id)) return true;
  if (message.size() > kMaxMessage) [[unlikely]] return host_.channel_fail(SessionError::OutOfMemory, StringView());
  const uint8_t id_code = size_code(channel_id);
  const uint32_t id_bytes = id_code == 0 ? 1 : id_code == 1 ? 2 : 4;
  const Channel* channel = find(channel_id);
  uint8_t tunnel = channel->tunnel && tunnels_ && tunnels_->dvc_tunnel_ready(channel->tunnel) ? channel->tunnel : 0;
  uint32_t max_pdu = kMaxPdu;
  if (tunnel) {   // (a tunnel too small for a PDU with a few bytes of data is not used)
    const uint32_t room = tunnels_->dvc_tunnel_max_pdu(tunnel);
    if (room < 1 + id_bytes + 4 + 16) tunnel = 0;
    else if (room < kMaxPdu) max_pdu = room;
  }
  ByteBuffer pdu(allocator_);
  // One Data PDU if it fits, else a Data First PDU with the length and as much as fits, then Data PDUs.
  if (1 + id_bytes + message.size() <= max_pdu) {
    if (!pdu.put8(header_byte(kData, 0, id_code)) || !put_sized(&pdu, id_code, channel_id) || !pdu.append(message)) [[unlikely]]
      return host_.channel_fail(SessionError::OutOfMemory, StringView());
    return send_pdu(pdu.view(), tunnel);
  }
  const uint32_t total = static_cast<uint32_t>(message.size());
  const uint8_t length_code = size_code(total);
  const uint32_t length_bytes = length_code == 0 ? 1 : length_code == 1 ? 2 : 4;
  uint64_t done = max_pdu - 1 - id_bytes - length_bytes;
  if (!pdu.put8(header_byte(kDataFirst, length_code, id_code)) || !put_sized(&pdu, id_code, channel_id) || !put_sized(&pdu, length_code, total) ||
      !pdu.append(message.first(done))) [[unlikely]]
    return host_.channel_fail(SessionError::OutOfMemory, StringView());
  if (!send_pdu(pdu.view(), tunnel)) return false;
  while (done < message.size()) {
    const uint64_t room = max_pdu - 1 - id_bytes;
    const uint64_t n = message.size() - done < room ? message.size() - done : room;
    pdu.clear();
    if (!pdu.put8(header_byte(kData, 0, id_code)) || !put_sized(&pdu, id_code, channel_id) || !pdu.append(message.subview(done, n))) [[unlikely]]
      return host_.channel_fail(SessionError::OutOfMemory, StringView());
    if (!send_pdu(pdu.view(), tunnel)) return false;
    done += n;
  }
  return true;
}

}  // namespace network::remote::rdp
