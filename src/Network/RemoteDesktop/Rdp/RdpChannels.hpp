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

// The RDP client's virtual channels beyond the clipboard: the static channels (MS-RDPBCGR 2.2.6) "drdynvc" (dynamic virtual channels,
// MS-RDPEDYC: Rdp/RdpDynamicChannels.hpp), "rdpsnd" (sound, MS-RDPEA: Rdp/RdpSound.hpp) and "rdpdr" (drives and printers, MS-RDPEFS:
// Rdp/RdpDevices.hpp), and on the dynamic ones display control (MS-RDPEDISP: Rdp/RdpDisplayControl.hpp), the graphics pipeline
// (MS-RDPEGFX: Rdp/RdpGfx.hpp), sound and the microphone (MS-RDPEAI: Rdp/RdpAudioInput.hpp). RdpSession owns one RdpChannelSet, which it
// asks for the channels to put in the Client Network Data, gives the channels' ids and messages to, and lets look at the time between
// messages (poll()).
//
// Everything here runs on the session's thread.
#pragma once
#include "Network/RemoteDesktop/RemoteSession.hpp"

namespace network::remote::rdp {

class DynamicChannels;
class DisplayControl;
class RdpSound;
class RdpAudioInput;
class RdpDevices;
class GraphicsPipeline;
class IGraphicsOutput;
class RailChannel;
class XpsPrinting;

// What a channel's code needs of the session.
class IChannelHost {
 public:
  virtual allocators::IAllocator& channel_allocator() = 0;
  // Sends one message on a static channel (in chunks of the channel chunk size, each with its CHANNEL_PDU_HEADER). False: the session failed.
  virtual bool send_channel(uint16_t channel_id, ConstByteView message) = 0;
  // Milliseconds of a clock that only goes forward.
  virtual uint64_t channel_now_ms() = 0;
  // Ends the session with an error (the first one counts). Returns false, for `return host.channel_fail(...)`.
  virtual bool channel_fail(SessionError error, StringView detail) = 0;

 protected:
  ~IChannelHost() = default;
};

// One static virtual channel's code: its name and options for the Client Network Data, and the messages that come on it (reassembled from
// their chunks).
class IStaticChannel {
 public:
  virtual const char* channel_name() const = 0;   // at most 7 characters
  virtual uint32_t channel_options() const = 0;   // CHANNEL_OPTION_* (MS-RDPBCGR 2.2.1.3.4.1)
  // The server joined the channel (`id`), or refused it (0): nothing is to be sent on it.
  virtual void channel_joined(uint16_t id) = 0;
  // One whole message from the server. False ends the session (the channel has called channel_fail() to say why).
  virtual bool channel_message(ConstByteView message) = 0;

 protected:
  ~IStaticChannel() = default;
};

constexpr uint32_t kChannelOptionInitialized = 0x80000000u, kChannelOptionEncryptRdp = 0x40000000u, kChannelOptionCompressRdp = 0x00800000u;

// The static channels of one connection and the code on them.
class RdpChannelSet final : private IChannelHost {
 public:
  static constexpr uint32_t kMaxStatic = 4;
  static constexpr uint64_t kMaxMessage = 16u << 20;   // a static channel message, reassembled

  // `graphics`: where the graphics pipeline (MS-RDPEGFX, Rdp/RdpGfx.hpp) draws; null (or a session that is not 32 bits per pixel) offers none.
  RdpChannelSet(allocators::IAllocator& allocator, IChannelHost& host, const SessionEnvironment& environment, const SessionSettings& settings,
                IGraphicsOutput* graphics = nullptr);
  ~RdpChannelSet();
  RdpChannelSet(const RdpChannelSet&) = delete;
  RdpChannelSet& operator=(const RdpChannelSet&) = delete;

  // Makes the channels the settings and the environment allow: drdynvc with display control always, and the graphics pipeline when it is
  // offered; sound when settings.sound and there is a mixer; the microphone when settings.microphone and there is a capture hub; rdpdr
  // when there is something for it (the shared folder, a printer, or sound, which Windows sends only to a client that has rdpdr). False if
  // memory ran out.
  [[nodiscard]] bool initialize();

  // --- for the connection sequence
  uint32_t static_count() const { return static_count_; }
  const char* static_name(uint32_t index) const;
  uint32_t static_options(uint32_t index) const;
  // The id the Server Network Data gave the index'th channel (0: none).
  void set_static_id(uint32_t index, uint16_t id);
  uint16_t static_id(uint32_t index) const;
  // The id is one of these channels'.
  bool owns(uint16_t id) const;
  // The server joined (`joined`) or refused the channel `id`.
  void joined(uint16_t id, bool joined);
  // The Client Info PDU's flags (MS-RDPBCGR 2.2.1.11.1.1) as these channels want them: INFO_NOAUDIOPLAYBACK without sound, INFO_AUDIOCAPTURE
  // with the microphone, INFO_RAIL (and no INFO_MAXIMIZESHELL) for a RemoteApp program.
  uint32_t info_flags(uint32_t flags) const;

  // --- while the session runs
  // A chunk on channel `id`: the CHANNEL_PDU_HEADER's length and flags and the chunk's data, already bulk decompressed by the session (the
  // static channels share one compression context, MS-RDPBCGR 3.1.5.2.3), so the flags' compression bits (16 to 23) are ignored here.
  // False ends the session.
  bool receive(uint16_t id, uint32_t total, uint32_t flags, ConstByteView data);
  // Timers: display control's settling, the microphone, the shared folder's change notifications. `activated`: the capability exchange is
  // over and the desktop is `width` x `height`. False ends the session.
  bool poll(uint64_t now_ms, bool activated, uint32_t width, uint32_t height);
  // How soon poll() wants to be called again (milliseconds; 0: no hurry).
  uint32_t poll_interval_ms() const;
  // The view wants the remote desktop to be `width` x `height` (MS-RDPEDISP); sent once it settles. False if display control is not open.
  bool request_resize(uint32_t width, uint32_t height);
  // Display control is open: the remote desktop can be resized (from any thread).
  bool can_resize() const;
  // The graphics pipeline is offered (the Client Core Data says so: RNS_UD_CS_SUPPORT_DYNVC_GFX_PROTOCOL), and in use (the server opened it).
  bool offers_graphics() const { return graphics_ != nullptr; }
  bool graphics_active() const;

  DynamicChannels* dynamic() { return dynamic_.get(); }
  RdpSound* sound() { return sound_.get(); }
  RdpDevices* devices() { return devices_.get(); }
  DisplayControl* display() { return display_.get(); }
  GraphicsPipeline* graphics() { return graphics_.get(); }
  // RemoteApp's channel ("rail", MS-RDPERP), made when the settings have a RemoteApp model (null otherwise).
  RailChannel* rail() { return rail_.get(); }
  // Easy Print's channels ("TSVCTKT", "XPSRD", MS-RDPEXPS), made when printers are offered and the environment has an Easy Print driver.
  XpsPrinting* xps() { return xps_.get(); }

 private:
  struct Static {
    IStaticChannel* channel = nullptr;
    uint16_t id = 0;
    bool joined = false, in_message = false;
    uint32_t total = 0;
    UniquePointer<ByteBuffer> incoming;
  };

  // IChannelHost for the channels: sends wait while the server has suspended the channels.
  allocators::IAllocator& channel_allocator() override { return allocator_; }
  bool send_channel(uint16_t channel_id, ConstByteView message) override;
  uint64_t channel_now_ms() override { return host_.channel_now_ms(); }
  bool channel_fail(SessionError error, StringView detail) override { return host_.channel_fail(error, detail); }

  bool add_static(IStaticChannel* channel);
  Static* find(uint16_t id);

  allocators::IAllocator& allocator_;
  IChannelHost& host_;
  const SessionEnvironment& environment_;
  const SessionSettings& settings_;
  Static statics_[kMaxStatic];
  uint32_t static_count_ = 0;
  bool suspended_ = false;
  struct Held {
    uint16_t id = 0;
    UniquePointer<ByteBuffer> message;
  };
  List<Held> held_;   // messages sent while suspended
  UniquePointer<DynamicChannels> dynamic_;
  UniquePointer<DisplayControl> display_;
  IGraphicsOutput* graphics_output_ = nullptr;
  UniquePointer<GraphicsPipeline> graphics_;
  UniquePointer<RdpSound> sound_;
  UniquePointer<RdpAudioInput> microphone_;
  UniquePointer<RdpDevices> devices_;
  UniquePointer<RailChannel> rail_;
  UniquePointer<XpsPrinting> xps_;   // (after devices_, whose printers it uses: gone first)
};

}  // namespace network::remote::rdp
