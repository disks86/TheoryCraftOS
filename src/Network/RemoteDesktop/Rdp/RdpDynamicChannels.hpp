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

// Dynamic virtual channels (MS-RDPEDYC), client side, over the static channel "drdynvc".
//
// The server sends its capabilities (version 1, or 2 and 3 with the four priority charges); this end answers with the version both have
// (at most 3). Then the server opens channels by name (Create Request): a channel whose name a listener was added for is opened and the
// listener told; any other name is refused (Create Response with CreationStatus 0xC0000001, as Windows' client answers). Messages come in
// one Data PDU, or as a Data First PDU with the total length and Data PDUs after it (reassembled up to kMaxMessage); version 3 may compress
// them (Data First Compressed, Data Compressed: RDP 8.0 Lite bulk compression with one history for the connection, Rdp/Rdp8Bulk.hpp) and
// sends Soft-Sync Requests (2.2.5.1): the tunnels it lists that are ready (IDvcTunnels, the UDP multitransport of Rdp/RdpMultitransport.hpp)
// are switched to in the Soft-Sync Response, and the channels listed for them then send there (in PDUs of at most the tunnel's size) and
// take their PDUs from there (tunnel_message()); a tunnel that goes away sends its channels back to TCP. On the lossy tunnel a message
// whose pieces were lost is dropped, not taken for an error. Either
// end may close a channel (Close; the other answers with Close). This end's messages go out in Data PDUs of at most kMaxPdu bytes, with a
// Data First PDU before them when one is not enough; they are not compressed.
//
// A listener plugs in with add_listener(name, listener) before the server opens its channel; the graphics pipeline
// ("Microsoft::Windows::RDS::Graphics", MS-RDPEGFX: Rdp/RdpGfx.hpp) is one. Listener calls come on the session's thread.
#pragma once
#include "Network/RemoteDesktop/Rdp/Rdp8Bulk.hpp"
#include "Network/RemoteDesktop/Rdp/RdpChannels.hpp"

namespace network::remote::rdp {

class DynamicChannels;
class IDvcTunnels;

// The code on one kind of dynamic channel.
class IDynamicChannelListener {
 public:
  // The server opens a channel with the listener's name, as `channel_id`. False refuses it (the server is told the creation failed). The
  // Create Response has not gone yet: nothing may be sent on the channel from here (send it after the first message, or from a poll).
  virtual bool dvc_opened(DynamicChannels& channels, uint32_t channel_id) = 0;
  // The Create Response of a channel the listener took has gone: the channel may be used (a protocol where the client speaks first, such as
  // the graphics pipeline's capabilities, sends from here). False ends the session.
  virtual bool dvc_created(DynamicChannels& channels, uint32_t channel_id) {
    (void)channels, (void)channel_id;
    return true;
  }
  // One whole message on the channel (reassembled and decompressed). False ends the session (the listener has called the host's
  // channel_fail() to say why).
  virtual bool dvc_message(DynamicChannels& channels, uint32_t channel_id, ConstByteView message) = 0;
  // The channel is closed (the server closed it, this end did, or the connection is ending). Nothing more is sent on it.
  virtual void dvc_closed(DynamicChannels& channels, uint32_t channel_id) = 0;

 protected:
  ~IDynamicChannelListener() = default;
};

class DynamicChannels final : public IStaticChannel {
 public:
  static constexpr uint32_t kMaxListeners = 16;
  static constexpr uint32_t kMaxChannels = 64;               // open at once
  static constexpr uint64_t kMaxMessage = 32u << 20;         // a message, reassembled
  static constexpr uint32_t kMaxPdu = 1600;                  // a PDU this end sends (CHANNEL_CHUNK_LENGTH)
  static constexpr uint32_t kCreationFailed = 0xC0000001u;   // STATUS_UNSUCCESSFUL: the CreationStatus of a refused channel
  static constexpr uint16_t kVersion = 3;

  // PDU commands (the high nibble of the header byte, MS-RDPEDYC 2.2.1).
  enum Command : uint8_t {
    kCreate = 0x01, kDataFirst = 0x02, kData = 0x03, kClose = 0x04, kCapabilities = 0x05, kDataFirstCompressed = 0x06, kDataCompressed = 0x07,
    kSoftSyncRequest = 0x08, kSoftSyncResponse = 0x09,
  };

  DynamicChannels(allocators::IAllocator& allocator, IChannelHost& host);
  ~DynamicChannels();
  DynamicChannels(const DynamicChannels&) = delete;
  DynamicChannels& operator=(const DynamicChannels&) = delete;

  // The decompressor's history. False if memory ran out.
  [[nodiscard]] bool initialize();
  // Channels named `name` go to `listener` (which must outlive this). False if the name is taken, too long or there are kMaxListeners.
  [[nodiscard]] bool add_listener(StringView name, IDynamicChannelListener& listener);

  // Sends a message on an open channel. False only if the session failed; a channel that is not open takes nothing (true).
  bool send(uint32_t channel_id, ConstByteView message);
  // Closes an open channel from this end (Close Request; the listener's dvc_closed() is called). False only if the session failed.
  bool close(uint32_t channel_id);
  bool is_open(uint32_t channel_id) const;
  // The name a channel was opened with (empty if it is not open).
  StringView channel_name_of(uint32_t channel_id) const;
  // The priority the server gave the channel when it opened it (0 to 3).
  uint8_t priority_of(uint32_t channel_id) const;

  // The version agreed (0 until the server's capabilities came) and the server's priority charges (version 2 and 3).
  uint16_t version() const { return version_; }
  uint16_t priority_charge(uint32_t index) const { return index < 4 ? charges_[index] : 0; }
  bool ready() const { return version_ != 0 && static_id_ != 0; }

  // Every channel is closed (the connection is ending): the listeners are told.
  void close_all();

  // The UDP tunnels channels may move to with Soft-Sync (null: none; must outlive this).
  void set_tunnels(IDvcTunnels* tunnels) { tunnels_ = tunnels; }
  // A DVC PDU that came on the tunnel of `tunnel_type` (1 UDPFECR, 3 UDPFECL). False only if the session failed.
  bool tunnel_message(uint32_t tunnel_type, ConstByteView pdu);
  // The tunnel is gone: its channels send on TCP again.
  void tunnel_closed(uint32_t tunnel_type);
  // The tunnel a channel sends on (0: TCP).
  uint32_t tunnel_of(uint32_t channel_id) const;

  // IStaticChannel ("drdynvc")
  const char* channel_name() const override { return "drdynvc"; }
  uint32_t channel_options() const override { return kChannelOptionInitialized | kChannelOptionEncryptRdp; }
  void channel_joined(uint16_t id) override { static_id_ = id; }
  bool channel_message(ConstByteView message) override;

 private:
  struct Listener {
    char name[64] = {};
    uint32_t length = 0;
    IDynamicChannelListener* listener = nullptr;
  };
  struct Channel {
    explicit Channel(allocators::IAllocator& allocator) : incoming(allocator) {}
    uint32_t id = 0;
    uint32_t listener = 0;   // index into listeners_
    uint8_t priority = 0;
    uint8_t tunnel = 0;      // the Soft-Sync tunnel type it moved to (0: TCP)
    bool in_message = false;
    bool closed = false;     // closed while its message was being delivered: forgotten once the listener returns
    uint64_t expected = 0;   // the length the Data First PDU gave
    ByteBuffer incoming;
  };

  bool handle_capabilities(ConstByteView pdu);
  bool handle_create(uint8_t header, ConstByteView pdu);
  bool handle_data(uint8_t command, uint8_t header, ConstByteView pdu);
  bool handle_close(uint8_t header, ConstByteView pdu);
  bool handle_soft_sync(ConstByteView pdu);
  bool deliver(Channel& channel, ConstByteView message);
  bool send_pdu(ConstByteView pdu, uint8_t tunnel = 0);
  Channel* find(uint32_t id);
  const Channel* find(uint32_t id) const;
  void drop(uint32_t id);   // forgets the channel (after its listener was told)
  bool protocol_error(const char* why);

  allocators::IAllocator& allocator_;
  IChannelHost& host_;
  Rdp8Decompressor decompressor_;
  Listener listeners_[kMaxListeners];
  uint32_t listener_count_ = 0;
  List<UniquePointer<Channel>> channels_;
  ByteBuffer scratch_;   // a decompressed PDU's data
  Channel* delivering_ = nullptr;   // the channel whose message a listener has now
  IDvcTunnels* tunnels_ = nullptr;
  bool lossy_input_ = false;   // the PDU being handled came on the lossy tunnel
  uint16_t static_id_ = 0;
  uint16_t version_ = 0;
  uint16_t charges_[4] = {};
};

}  // namespace network::remote::rdp
