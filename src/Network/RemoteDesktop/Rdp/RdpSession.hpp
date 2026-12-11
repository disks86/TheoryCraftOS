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

// The Remote Desktop Protocol, client side (MS-RDPBCGR), as a RemoteSession. See docs/RemoteDesktop.md.
//
// The connection (MS-RDPBCGR 1.3.1.1): X.224 with RDP negotiation (TLS, CredSSP and CredSSP with the early user authorization result are
// offered; the server picks), TLS, Network Level Authentication (CredSSP with NTLM: Rdp/CredSsp.hpp), MCS Connect Initial with the GCC
// conference and the client's core, security, network (the clipboard channel) and cluster data, erect domain, attach user, the channel joins,
// the Client Info PDU (with auto-logon when a password is known), licensing (Rdp/RdpLicensing.hpp: a server that sends STATUS_VALID_CLIENT,
// or the whole MS-RDPELE exchange for a server with a licence server), the capability exchange and the finalization; then the server's
// fast-path and slow-path updates and this end's fast-path (or slow-path) input. A Deactivate All starts the capability exchange over
// (a server that changes the desktop size, a reconnection).
//
// Pictures: bitmap updates, uncompressed or compressed with interleaved RLE (8 to 24 bits per pixel) or the planar codec (32), and surface
// commands (Rdp/RdpSurfaceCommands.hpp) with RemoteFX (Rdp/RdpRfx.hpp), NSCodec (Rdp/RdpNsc.hpp) or uncompressed pictures, and drawing
// orders (Rdp/RdpOrders.hpp, MS-RDPEGDI: every primary order but DrawNineGrid and MultiDrawNineGrid, the bitmap (revision 1, 2 and 3), colour
// table, glyph, fragment, brush and offscreen caches, Switch Surface and Frame Marker; drawn by Rdp/RdpGdi.hpp). Bulk compression
// (Rdp/RdpBulk.hpp: RDP 4.0, 5.0, 6.0 and 6.1, offered as 6.1) of the slow-path and fast-path updates (one context) and of the static
// virtual channels (another). Pointers: the system pointers, colour, new (1 to 32 bits) and large pointers and the pointer cache. The
// clipboard: text both ways over the cliprdr channel (MS-RDPECLIP).
//
// Not done (the server is not offered them, so it does not use them): Standard RDP Security (servers that allow nothing but it are refused
// with Unsupported), the persistent bitmap cache (the Persistent Key List sent is empty), the DrawNineGrid, Stream Bitmap and GDI+ orders,
// the graphics pipeline (GFX) and RemoteFX Progressive, dynamic virtual channels (and so display resizing while connected), sound, drive and
// printer redirection, auto-reconnect and server redirection.
#pragma once
#include "Network/RemoteDesktop/RemoteSession.hpp"

namespace network::remote::rdp {

class RdpLicensing;
class BulkDecompressor;
class SurfaceCommands;
class DrawingOrders;

class RdpSession final : public RemoteSession {
 public:
  RdpSession(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host);
  ~RdpSession();

  // The protocol security the server chose (MS-RDPBCGR 2.2.1.2.1: PROTOCOL_SSL 1, PROTOCOL_HYBRID 2, PROTOCOL_HYBRID_EX 8), once negotiated.
  uint32_t selected_protocol() const { return selected_protocol_; }
  // The server's last Set Error Info code (MS-RDPBCGR 2.2.5.1.1), 0 if it sent none.
  uint32_t error_info() const { return error_info_; }
  // A sentence for an error info code ("Another user connected to the session."); null for codes that are not errors.
  static const char* error_info_text(uint32_t code);

  // The PDU parsers, public for the tests: each takes what one PDU carries, after its headers.
  struct Pdu {
    bool fast_path = false;
    uint16_t channel = 0;        // slow path: the MCS channel it came on
    ConstByteView data;          // slow path: the MCS user data; fast path: the updates (after the header and length)
    uint8_t header = 0;          // fast path: fpOutputHeader
  };

 protected:
  void protocol_main() override;
  bool send_input(const InputEvent& event) override;
  bool send_clipboard(StringView text) override;

 private:
  struct Capabilities;
  struct PointerCache;
  struct Clipboard;
  enum class Step : uint8_t { Retry, Failed, Done };

  // --- connection
  Step connect_secure();                                      // TCP, X.224 negotiation, TLS, CredSSP
  bool negotiate();
  Step authenticate_nla();
  bool read_tsrequest(ByteBuffer* out);
  bool mcs_connect();
  bool parse_connect_response(ConstByteView data);
  bool parse_server_data(ConstByteView blocks);
  bool attach_and_join();
  bool join_channel(uint16_t channel);
  bool send_client_info();
  bool licensing();
  bool activate();                                            // capability exchange and finalization (again after Deactivate All)
  bool process_demand_active(ConstByteView pdu);
  bool send_confirm_active();
  bool send_finalization();
  bool run();                                                 // the session after activation

  // --- reading and writing PDUs
  bool read_pdu(Pdu* pdu, bool idle);
  // Wraps `payload` for the slow path: TPKT, X.224 data and MCS Send Data Request on `channel`.
  bool send_mcs(uint16_t channel, ConstByteView payload);
  // A Share Data PDU of `type` (PDUTYPE2_*) on the I/O channel.
  bool send_data_pdu(uint8_t type, ConstByteView body);
  bool send_x224(ConstByteView payload);                     // TPKT + X.224 data header
  bool handle_slow_path(const Pdu& pdu);
  bool handle_share_control(ConstByteView data);
  bool handle_data_pdu(uint8_t type, ConstByteView body);
  bool handle_fast_path(const Pdu& pdu);
  bool handle_fast_path_update(uint8_t code, ConstByteView data);
  bool handle_bitmap_update(ConstByteView data);
  bool handle_orders(ConstByteView orders, uint32_t count);   // the drawing orders of one update (Rdp/RdpOrders.hpp)
  bool handle_palette(ConstByteView data);
  bool handle_pointer(uint16_t type, ConstByteView data);   // a TS_PTRMSGTYPE_* message
  bool decode_pointer_shape(uint32_t xor_bpp, ConstByteView data, bool large, bool with_bpp);
  bool handle_virtual_channel(uint16_t channel, ConstByteView data);
  // Undoes the bulk compression of one PDU (`flags`: PACKET_* and the type) with `context`; `*data` becomes what it holds.
  bool decompress(BulkDecompressor& context, uint8_t flags, ConstByteView* data);
  bool handle_clipboard_pdu(ConstByteView data);
  bool send_virtual_channel(uint16_t channel, ConstByteView data);
  bool send_clipboard_pdu(uint16_t type, uint16_t flags, ConstByteView body);
  bool send_format_list();
  bool disconnect_ultimatum(uint8_t reason);
  void end_with_error_info();

  // --- input
  bool send_fast_path_events(ConstByteView events, uint32_t count);
  bool send_slow_path_events(ConstByteView events, uint32_t count);
  bool send_scancode(uint16_t code, bool pressed);
  bool send_mouse(uint16_t flags, int32_t x, int32_t y);
  bool send_mouse_x(uint16_t flags, int32_t x, int32_t y);
  bool send_unicode(uint16_t unit, bool pressed);
  bool send_sync(uint32_t locks);

  bool fast_path_input() const;

  UniquePointer<Capabilities> caps_;
  UniquePointer<PointerCache> pointers_;
  UniquePointer<Clipboard> clipboard_;
  UniquePointer<RdpLicensing> license_;
  UniquePointer<BulkDecompressor> bulk_;           // the updates' compression context (slow and fast path share it)
  UniquePointer<BulkDecompressor> channel_bulk_;   // the static virtual channels'
  UniquePointer<SurfaceCommands> surface_;         // Set/Stream Surface Bits and Frame Marker (RemoteFX, NSCodec)
  UniquePointer<DrawingOrders> orders_;            // the drawing orders and their caches
  ByteBuffer pdu_buffer_;          // the PDU being read
  List<uint32_t> bitmap_;          // a bitmap update's picture being decoded
  ByteBuffer fragments_;           // a fast-path update in fragments
  uint8_t fragment_code_ = 0;
  bool in_fragments_ = false;
  uint32_t selected_protocol_ = 0;
  uint32_t server_version_ = 0;
  uint32_t error_info_ = 0;
  uint16_t user_channel_ = 0, io_channel_ = 1003, message_channel_ = 0, clip_channel_ = 0;
  uint16_t server_channel_ = 0x03EA; // the server's MCS user (the Demand Active's pduSource)
  uint32_t share_id_ = 0;
  uint8_t buttons_ = 0;            // the pointer buttons the server thinks are down
  uint32_t palette_[256] = {};
  bool activated_ = false, deactivated_ = false;
  bool suppressed_ = false;
};

UniquePointer<RemoteSession> make_rdp_session(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host);

}  // namespace network::remote::rdp
