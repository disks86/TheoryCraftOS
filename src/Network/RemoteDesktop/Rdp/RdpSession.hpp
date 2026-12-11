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
// offered, and RDSTLS when a broker's redirection gave an encrypted password; the server picks, and a server that allows only Standard RDP
// Security - by its negotiation failure, its choice or by sending no negotiation response, as RDP 4 and 5 servers do - gets a connection
// without TLS), TLS, Network Level Authentication (CredSSP with NTLM: Rdp/CredSsp.hpp), MCS Connect Initial with the GCC conference and the
// client's core, security, network (the clipboard channel) and cluster data, erect domain, attach user, the channel joins, with Standard RDP
// Security the Security Exchange (Rdp/RdpSecurity.hpp: the server's RSA key, put to the user as an unknown certificate is, then every PDU
// encrypted and signed: RC4 at 40, 56 or 128 bits with the MAC and the salted MAC and key updates every 4096 packets, or FIPS Triple DES with
// HMAC-SHA-1, the slow path, the fast path both ways, licensing and the virtual channels), the Client Info PDU (with auto-logon when a password
// is known, and the auto-reconnect cookie's answer), licensing (Rdp/RdpLicensing.hpp: a server that sends STATUS_VALID_CLIENT, or the whole
// MS-RDPELE exchange for a server with a licence server), the capability exchange and the finalization; then the server's fast-path and
// slow-path updates and this end's fast-path (or slow-path) input. A Deactivate All starts the capability exchange over (a server that
// changes the desktop size, a reconnection).
//
// Server redirection (Rdp/RdpRedirection.hpp): the standard-security and enhanced-security Server Redirection PDUs; the session is connected
// again to the target (its address, its addresses, its names, or the same server), with the routing token in the X.224 Connection Request,
// the session's identifier in the cluster data, the user name, domain and password (or the encrypted password cookie, verbatim, over RDSTLS
// and in the Client Info PDU) the broker gave, and the target's certificate accepted as the broker named it. LB_NOREDIRECT keeps the
// information for later reconnections; at most kMaxRedirections redirections follow each other.
//
// Automatic reconnection (Rdp/RdpAutoReconnect.hpp): the cookie of the Save Session Info PDU is kept; a connection that is lost (not ended
// by the user, nor by the server with error info or a Disconnect Provider Ultimatum) is made again a few times with growing pauses (the state
// is Reconnecting meanwhile), the Client Info PDU carrying the cookie's answer. An Auto-Reconnect Status PDU (the server did not take it)
// drops the cookie and the server's sign-in goes on as usual. The logon notifications give the session's identifier.
//
// Pictures: bitmap updates, uncompressed or compressed with interleaved RLE (8 to 24 bits per pixel) or the planar codec (32), and surface
// commands (Rdp/RdpSurfaceCommands.hpp) with RemoteFX (Rdp/RdpRfx.hpp), NSCodec (Rdp/RdpNsc.hpp) or uncompressed pictures, and drawing
// orders (Rdp/RdpOrders.hpp, MS-RDPEGDI: every primary order but DrawNineGrid and MultiDrawNineGrid, the bitmap (revision 1, 2 and 3), colour
// table, glyph, fragment, brush and offscreen caches, Switch Surface and Frame Marker; drawn by Rdp/RdpGdi.hpp). Bulk compression
// (Rdp/RdpBulk.hpp: RDP 4.0, 5.0, 6.0 and 6.1, offered as 6.1) of the slow-path and fast-path updates (one context) and of the static
// virtual channels (another). Pointers: the system pointers, colour, new (1 to 32 bits) and large pointers and the pointer cache. The
// clipboard: text both ways over the cliprdr channel (MS-RDPECLIP).
//
// The other channels (Rdp/RdpChannels.hpp, one RdpChannelSet): dynamic virtual channels over "drdynvc" (MS-RDPEDYC, with RDP 8.0 bulk
// compression: Rdp/Rdp8Bulk.hpp), and on them display control (MS-RDPEDISP: the remote desktop follows the window's size, through a
// Deactivate All and a new capability exchange), sound over "rdpsnd" or its dynamic channels (MS-RDPEA), the microphone (MS-RDPEAI, when
// turned on), device redirection over "rdpdr" (MS-RDPEFS: the /Desktop folder as a drive when turned on, and the printers), and the
// graphics pipeline (MS-RDPEGFX, Rdp/RdpGfx.hpp: offered at 32 bits per pixel; its surfaces are composited onto the framebuffer at each
// End Frame, with ClearCodec, RemoteFX Progressive, AVC420/AVC444, planar, alpha, RemoteFX and uncompressed pictures).
//
// Drawing orders (Rdp/RdpOrders.hpp, drawn by Rdp/RdpGdi.hpp): the primary orders but DrawNineGrid, the secondary orders (bitmap caches
// revisions 1 to 3, colour tables, glyphs, brushes), offscreen bitmaps and frame markers; the bitmap caches of revision 2 with an empty
// Persistent Key List.
//
// The message channel (auto-detection, heartbeats) and the UDP multitransport with Soft-Sync: Rdp/RdpMultitransport.hpp.
//
// Not done (the server is not offered them, so it does not use them): the persistent bitmap cache (the Persistent Key List sent is empty),
// the DrawNineGrid, Stream Bitmap and GDI+ orders, the graphics pipeline's window and scaled mappings and its persistent cache,
// serial and parallel port redirection, static channels over UDP (TRANSPORTTYPE_UDP_PREFERRED). A redirection to a smart-card sign-in (LB_SMARTCARD_LOGON) goes on when this computer's
// smart-card readers are offered (SessionSettings::smart_cards, through rdpdr: Rdp/RdpSmartCard.hpp) and fails with Unsupported when they are not.
#pragma once
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Network/RemoteDesktop/Rdp/RdpMultitransport.hpp"
#include "Utility/ByteStream.hpp"

namespace network::kerberos {
class TicketCache;
enum class KrbStatus : uint8_t;
}

namespace network::remote::rdp {

class RdpLicensing;
class BulkDecompressor;
class SurfaceCommands;
class RdpChannelSet;
class DrawingOrders;
class PersistentBitmapStore;

class RdpSession final : public RemoteSession, private IMultitransportHost {
 public:
  RdpSession(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host);
  ~RdpSession();

  // The protocol security the server chose (MS-RDPBCGR 2.2.1.2.1: PROTOCOL_RDP 0, PROTOCOL_SSL 1, PROTOCOL_HYBRID 2, PROTOCOL_RDSTLS 4,
  // PROTOCOL_HYBRID_EX 8), once negotiated.
  uint32_t selected_protocol() const { return selected_protocol_; }
  // With Standard RDP Security: the encryption method (ENCRYPTION_METHOD_*) and level the server chose; 0 otherwise.
  uint32_t encryption_method() const;
  uint32_t encryption_level() const;
  // The session the server said this connection is in (the logon notification, a redirection); 0 until one did.
  uint32_t session_id() const { return session_id_; }
  // Server redirections followed and automatic reconnections made, in all.
  uint32_t redirection_count() const { return redirection_count_; }
  uint32_t reconnection_count() const { return reconnection_count_; }

  static constexpr uint32_t kMaxRedirections = 5;   // (one after another without a session in between: a loop)
  static constexpr uint32_t kMaxReconnectAttempts = 5;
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
  bool protocol_can_resize() const override;
  bool protocol_poll() override;

 private:
  struct Capabilities;
  struct PointerCache;
  struct Clipboard;
  struct StandardSecurity;
  struct Links;
  enum class Step : uint8_t { Retry, Failed, Done, Downgrade, Reconnect };   // Reconnect: with the credentials as they are now
  enum class Outcome : uint8_t { Ended, Redirect, Lost };
  struct ChannelHost;   // the session as the channels' IChannelHost

  // --- connection
  Outcome connect_and_run();                                  // one connection from TCP to its end
  [[nodiscard]] bool reset_connection();   // what one connection knew, forgotten before the next (false: memory ran out)
  bool network_failure() const;                               // the failure pending is the connection's, not the server's or the user's
  Step connect_secure();                                      // TCP, X.224 negotiation, TLS, CredSSP or RDSTLS
  bool negotiate(bool* downgrade);   // *downgrade: the server allows only Standard RDP Security, and a new connection should offer it
  Step authenticate_nla();
  // The password has expired: a new one asked for and set through the domain (RdpPasswordChange.cpp). `tried`: how Kerberos fared.
  Step change_expired_password(kerberos::KrbStatus tried);
  Step authenticate_rdstls();
  bool security_exchange();                                   // Standard RDP Security: the server's key and the client random
  bool parse_server_security(ByteReader& b, uint32_t method, uint32_t level);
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
  void save_persistent();   // what the bitmap caches hold to the persistent store, at the end of a connection
  bool run();                                                 // the session after activation

  // --- reading and writing PDUs
  bool read_pdu(Pdu* pdu, bool idle);
  // Wraps `payload` for the slow path: TPKT, X.224 data and MCS Send Data Request on `channel`.
  bool send_mcs_raw(uint16_t channel, ConstByteView payload);
  // The same with the security header: `flags` (SEC_INFO_PKT, SEC_LICENSE_PKT) and, with Standard RDP Security, encrypted and signed.
  bool send_mcs(uint16_t channel, ConstByteView payload, uint16_t flags = 0);
  // Standard RDP Security: the security header of an encrypted PDU, read (after its flags) into `signature` and `*padding`.
  bool read_security_trailer(ByteReader& r, uint8_t signature[8], uint8_t* padding);
  // Decrypts what `r` has left into decrypted_ and checks it; *out is the plaintext.
  bool decrypt_rest(ByteReader& r, const uint8_t signature[8], uint8_t padding, bool salted, ConstByteView* out);
  // With Standard RDP Security: takes the security header off `*data` (decrypting and checking it if it says so) and gives its flags.
  bool unwrap_security(ConstByteView* data, uint16_t* flags);
  // A Share Data PDU of `type` (PDUTYPE2_*) on the I/O channel.
  bool send_data_pdu(uint8_t type, ConstByteView body);
  bool send_x224(ConstByteView payload);                     // TPKT + X.224 data header
  bool handle_slow_path(const Pdu& pdu);
  // The MCS message channel (2.2.1.12.x): Initiate Multitransport Requests, Auto-Detect Requests, Heartbeats.
  bool handle_message_channel(uint16_t sec, ConstByteView data);
  // IMultitransportHost
  bool mt_send_message_channel(uint16_t flags, ConstByteView payload) override;
  ConstByteView mt_tcp_certificate() const override { return server_certificate(); }
  bool mt_dvc_pdu(uint32_t tunnel_type, ConstByteView pdu) override;
  void mt_tunnel_closed(uint32_t tunnel_type) override;
  bool handle_license(uint16_t flags, ConstByteView message);
  bool handle_redirection(ConstByteView packet);              // a Server Redirection Packet; false (redirect_ set) if the session moves
  bool apply_redirection();                                   // the next connection goes where the redirection said
  bool handle_save_session_info(ConstByteView body);
  bool can_reconnect() const;
  void on_activated();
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
  UniquePointer<StandardSecurity> standard_;
  UniquePointer<Links> links_;
  UniquePointer<ChannelHost> channel_host_;
  UniquePointer<RdpChannelSet> channels_;
  UniquePointer<Multitransport> multitransport_;   // auto-detection and the UDP tunnels (MS-RDPEMT)
  UniquePointer<DrawingOrders> orders_;            // the drawing orders and their caches
  UniquePointer<PersistentBitmapStore> store_;     // the persistent bitmap caches on disk (null without the system's files)
  ByteBuffer pdu_buffer_;          // the PDU being read
  ByteBuffer decrypted_;           // the PDU being read, decrypted
  List<uint32_t> bitmap_;          // a bitmap update's picture being decoded
  ByteBuffer fragments_;           // a fast-path update in fragments
  uint8_t fragment_code_ = 0;
  bool in_fragments_ = false;
  uint32_t selected_protocol_ = 0;
  bool extended_client_data_ = false;   // the negotiation response's EXTENDED_CLIENT_DATA_SUPPORTED
  uint8_t heartbeat_period_ = 0, heartbeat_missed_ = 0;   // the server's Heartbeat PDU (2.2.16.1): seconds, and the periods to give up after
  uint64_t heartbeat_ms_ = 0;
  UniquePointer<kerberos::TicketCache> kerberos_tickets_;   // the session's Kerberos tickets (in memory only), made at the first sign-in
  uint32_t server_version_ = 0;
  uint32_t error_info_ = 0;
  uint16_t user_channel_ = 0, io_channel_ = 1003, message_channel_ = 0, clip_channel_ = 0;
  uint16_t server_channel_ = 0x03EA; // the server's MCS user (the Demand Active's pduSource)
  uint32_t share_id_ = 0;
  uint8_t buttons_ = 0;            // the pointer buttons the server thinks are down
  uint32_t palette_[256] = {};
  bool activated_ = false, deactivated_ = false;
  bool suppressed_ = false;
  bool ever_activated_ = false;    // this connection reached the session
  bool ultimatum_ = false;         // the server sent a Disconnect Provider Ultimatum
  bool redirect_ = false;          // a Server Redirection PDU moves the session
  bool lost_ = false;              // the connection broke and can be made again
  bool rdp_only_ = false;          // the server allows only Standard RDP Security: offer nothing else
  uint32_t session_id_ = 0;
  uint32_t redirection_count_ = 0, reconnection_count_ = 0;
  bool resizable_ = false;         // display control is open (atomic: the window asks)
};

UniquePointer<RemoteSession> make_rdp_session(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host);

}  // namespace network::remote::rdp
