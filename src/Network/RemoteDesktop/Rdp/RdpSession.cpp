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

#include "Network/RemoteDesktop/Rdp/RdpSession.hpp"
#include "Network/RemoteDesktop/RemoteKeys.hpp"
#include "Network/Kerberos/ServerKdcTransport.hpp"
#include "Network/RemoteDesktop/Rdp/CredSsp.hpp"
#include "Network/RemoteDesktop/Rdp/RdpBulk.hpp"
#include "Network/RemoteDesktop/Rdp/RdpChannels.hpp"
#include "Network/RemoteDesktop/Rdp/RdpCodecs.hpp"
#include "Network/RemoteDesktop/Rdp/RdpGfx.hpp"
#include "Network/RemoteDesktop/Rdp/RdpAutoReconnect.hpp"
#include "Network/RemoteDesktop/Rdp/RdpLicensing.hpp"
#include "Network/RemoteDesktop/Rdp/RdpOrders.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRail.hpp"
#include "Network/RemoteDesktop/Rdp/RdpPersistentCache.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSurfaceCommands.hpp"
#include "Network/RemoteDesktop/Rdp/RdpRedirection.hpp"
#include "Network/RemoteDesktop/Rdp/RdpSecurity.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace network::remote::rdp {

namespace {

// --- MS-RDPBCGR constants -----------------------------------------------------------------------------------------------------------
constexpr uint32_t kProtocolRdp = 0, kProtocolSsl = 1, kProtocolHybrid = 2, kProtocolHybridEx = 8;
constexpr uint8_t kNegRequest = 1, kNegResponse = 2, kNegFailure = 3;

// MCS DomainMCSPDU choices (T.125), shifted into place in the first byte of each PDU.
constexpr uint8_t kMcsErectDomainRequest = 1, kMcsDisconnectUltimatum = 8, kMcsAttachUserRequest = 10, kMcsAttachUserConfirm = 11,
                  kMcsChannelJoinRequest = 14, kMcsChannelJoinConfirm = 15, kMcsSendDataRequest = 25, kMcsSendDataIndication = 26;
constexpr uint16_t kMcsUserBase = 1001;

// Negotiation failure codes (2.2.1.2.2).
constexpr uint32_t kSslRequiredByServer = 1, kSslNotAllowedByServer = 2, kSslCertNotOnServer = 3, kHybridRequiredByServer = 5, kSslWithUserAuthRequired = 6;

// Client Cluster Data flags (2.2.1.3.5): redirection supported, version 6, and the redirected session's identifier.
constexpr uint32_t kRedirectionSupported = 0x00000001, kRedirectedSessionIdValid = 0x00000002, kRedirectionVersion6 = 0x05 << 2;

// The pauses before the attempts of an automatic reconnection.
constexpr uint32_t kReconnectDelaysMs[RdpSession::kMaxReconnectAttempts] = {0, 1000, 2000, 4000, 8000};

// Share control PDU types (2.2.8.1.1.1.1), with TS_PROTOCOL_VERSION in the high bits.
constexpr uint16_t kPduDemandActive = 1, kPduConfirmActive = 3, kPduDeactivateAll = 6, kPduData = 7, kPduServerRedirect = 10, kProtocolVersion = 0x10;

// Share data PDU types (pduType2).
constexpr uint8_t kPdu2Update = 2, kPdu2Control = 20, kPdu2Pointer = 27, kPdu2Input = 28, kPdu2Synchronize = 31, kPdu2RefreshRect = 33,
                  kPdu2PlaySound = 34, kPdu2SuppressOutput = 35, kPdu2ShutdownDenied = 37, kPdu2SaveSessionInfo = 38, kPdu2FontList = 39,
                  kPdu2FontMap = 40, kPdu2SetKeyboardIndicators = 41, kPdu2SetKeyboardImeStatus = 45, kPdu2SetErrorInfo = 47, kPdu2ArcStatus = 50,
                  kPdu2StatusInfo = 54, kPdu2MonitorLayout = 55;

// Capability set types (2.2.1.13.1.1.1).
constexpr uint16_t kCapGeneral = 1, kCapBitmap = 2, kCapOrder = 3, kCapBitmapCache = 4, kCapControl = 5, kCapActivation = 7, kCapPointer = 8, kCapShare = 9,
                   kCapColorCache = 10, kCapSound = 12, kCapInput = 13, kCapFont = 14, kCapBrush = 15, kCapGlyphCache = 16, kCapOffscreenCache = 17,
                   kCapVirtualChannel = 20, kCapMultifragment = 26, kCapLargePointer = 27, kCapSurfaceCommands = 28, kCapBitmapCodecs = 29;

// General capability extraFlags, input flags.
constexpr uint16_t kFastPathOutput = 0x0001, kLongCredentials = 0x0004, kEncSaltedChecksum = 0x0010, kNoBitmapCompressionHeader = 0x0400;
constexpr uint16_t kInputScancodes = 0x0001, kInputMouseX = 0x0004, kInputFastPath = 0x0008, kInputUnicode = 0x0010, kInputFastPath2 = 0x0020, kInputHorizontalWheel = 0x0100;

// Fast-path output (2.2.9.1.2).
constexpr uint8_t kFpUpdateOrders = 0, kFpUpdateBitmap = 1, kFpUpdatePalette = 2, kFpUpdateSynchronize = 3, kFpUpdateSurfaceCommands = 4, kFpUpdatePointerNull = 5,
                  kFpUpdatePointerDefault = 6, kFpUpdatePointerPosition = 8, kFpUpdateColorPointer = 9, kFpUpdateCachedPointer = 10, kFpUpdatePointer = 11,
                  kFpUpdateLargePointer = 12;
constexpr uint8_t kFragmentSingle = 0, kFragmentLast = 1, kFragmentFirst = 2, kFragmentNext = 3;

// Slow-path update types and pointer message types.
constexpr uint16_t kUpdateOrders = 0, kUpdateBitmap = 1, kUpdatePalette = 2, kUpdateSynchronize = 3;
constexpr uint16_t kPointerSystem = 1, kPointerPosition = 3, kPointerColor = 6, kPointerCached = 7, kPointerNew = 8, kPointerLarge = 9;
constexpr uint32_t kSystemPointerNull = 0, kSystemPointerDefault = 0x7F00;

// Input events.
constexpr uint16_t kPtrMove = 0x0800, kPtrDown = 0x8000, kPtrButton1 = 0x1000, kPtrButton2 = 0x2000, kPtrButton3 = 0x4000, kPtrWheel = 0x0200,
                   kPtrHorizontalWheel = 0x0400, kPtrWheelNegative = 0x0100, kPtrXDown = 0x8000, kPtrXButton1 = 0x0001, kPtrXButton2 = 0x0002;
constexpr uint8_t kFpInputScancode = 0, kFpInputMouse = 1, kFpInputMouseX = 2, kFpInputSync = 3, kFpInputUnicode = 4;
constexpr uint8_t kFpKeyRelease = 0x01, kFpKeyExtended = 0x02, kFpKeyExtended1 = 0x04;
constexpr uint16_t kSlowInputSync = 0, kSlowInputScancode = 4, kSlowInputUnicode = 5, kSlowInputMouse = 0x8001, kSlowInputMouseX = 0x8002;
constexpr uint16_t kKbdExtended = 0x0100, kKbdExtended1 = 0x0200, kKbdRelease = 0x8000;

// Virtual channels.
constexpr uint32_t kChannelFirst = 0x01, kChannelLast = 0x02, kChannelShowProtocol = 0x10;
constexpr uint32_t kChannelChunk = 1600;
constexpr uint32_t kClipChannelOptions = 0x80000000u | 0x40000000u | 0x00800000u | 0x00200000u;   // INITIALIZED | ENCRYPT_RDP | COMPRESS_RDP | SHOW_PROTOCOL

// MS-RDPECLIP.
constexpr uint16_t kCbMonitorReady = 1, kCbFormatList = 2, kCbFormatListResponse = 3, kCbFormatDataRequest = 4, kCbFormatDataResponse = 5, kCbTempDirectory = 6,
                   kCbClipCaps = 7, kCbFileContentsRequest = 8, kCbFileContentsResponse = 9, kCbLockClipdata = 10, kCbUnlockClipdata = 11;
constexpr uint16_t kCbResponseOk = 1, kCbResponseFail = 2;
constexpr uint32_t kCbUseLongFormatNames = 0x02, kCfText = 1, kCfOemText = 7, kCfUnicodeText = 13;

constexpr uint32_t kMaxBitmapSide = 8192;
constexpr uint32_t kPointerCacheSize = 25;
constexpr uint64_t kMaxReassembly = 64u << 20;   // a fast-path update or channel message in fragments

// --- writing helpers ------------------------------------------------------------------------------------------------------------------
bool put_be16(ByteBuffer* b, uint32_t v) { return b->put8(static_cast<uint8_t>(v >> 8)) && b->put8(static_cast<uint8_t>(v)); }
bool patch_le16(ByteBuffer* b, uint64_t at, uint32_t v) { return b->patch8(at, static_cast<uint8_t>(v)) && b->patch8(at + 1, static_cast<uint8_t>(v >> 8)); }

// PER length determinant (X.691 10.9: one byte below 128, else two with the top bit set).
bool per_length(ByteBuffer* b, uint64_t length) {
  if (length < 0x80) return b->put8(static_cast<uint8_t>(length));
  if (length > 0x3FFF) [[unlikely]] return false;
  return b->put8(static_cast<uint8_t>(0x80 | (length >> 8))) && b->put8(static_cast<uint8_t>(length));
}

bool read_per_length(ByteReader& r, uint32_t* length) {
  const uint8_t b = r.u8();
  *length = (b & 0x80) ? ((b & 0x7Fu) << 8) | r.u8() : b;
  return r.ok();
}

// BER (X.690) for the MCS connect PDUs.
bool ber_length(ByteBuffer* b, uint64_t length) {
  if (length < 0x80) return b->put8(static_cast<uint8_t>(length));
  if (length < 0x100) return b->put8(0x81) && b->put8(static_cast<uint8_t>(length));
  if (length > 0xFFFF) [[unlikely]] return false;
  return b->put8(0x82) && put_be16(b, static_cast<uint32_t>(length));
}

bool ber_integer(ByteBuffer* b, uint32_t v) {
  uint32_t bytes = v < 0x80 ? 1 : v < 0x8000 ? 2 : v < 0x800000 ? 3 : 4;
  if (!b->put8(0x02) || !b->put8(static_cast<uint8_t>(bytes))) return false;
  for (uint32_t i = bytes; i-- > 0;)
    if (!b->put8(static_cast<uint8_t>(i < 4 ? v >> (8 * i) : 0))) return false;
  return true;
}

bool ber_wrap(ByteBuffer* out, uint8_t tag, ConstByteView content) { return out->put8(tag) && ber_length(out, content.size()) && out->append(content); }

bool domain_parameters(ByteBuffer* out, const uint32_t (&values)[8]) {
  ByteBuffer seq(out->allocator());
  for (uint32_t v : values)
    if (!ber_integer(&seq, v)) return false;
  return ber_wrap(out, 0x30, seq.view());
}

// BER reading: a tag of one byte (or 0x7F and one more), the length.
bool ber_read_header(ByteReader& r, uint32_t* tag, uint64_t* length) {
  uint32_t t = r.u8();
  if (t == 0x7F) t = 0x7F00 | r.u8();
  uint64_t n = r.u8();
  if (n & 0x80) {
    const uint32_t count = n & 0x7F;
    if (count == 0 || count > 4) [[unlikely]] return false;
    n = 0;
    for (uint32_t i = 0; i < count; ++i) n = (n << 8) | r.u8();
  }
  *tag = t;
  *length = n;
  return r.ok() && n <= r.remaining();
}

// UTF-8 into a fixed field of UTF-16LE (at most `bytes` - 2 bytes of text, the rest zero).
bool put_utf16_field(ByteBuffer* out, StringView text, uint32_t bytes) {
  ByteBuffer units(out->allocator());
  if (!util::append_utf16le(&units, text)) {
    units.clear();   // (not valid UTF-8: the field stays empty)
  }
  uint64_t n = units.size() > bytes - 2 ? bytes - 2 : units.size();
  n &= ~uint64_t{1};
  return out->append(units.view().first(n)) && out->put_zeros(bytes - n);
}

// The text of a Client Info string: UTF-16LE with its terminating zero; `length` gets the byte count without it.
bool utf16_with_null(ByteBuffer* out, StringView text, uint64_t* length) {
  if (!util::append_utf16le(out, text)) [[unlikely]] return false;
  *length = out->size();
  return out->put16(0);
}

// The capability set header around what `body` appends.
template <class Body>
bool capability(ByteBuffer* out, uint16_t type, uint32_t* count, Body&& body) {
  const uint64_t at = out->size();
  if (!out->put16(type) || !out->put16(0) || !body(out)) [[unlikely]] return false;
  ++*count;
  return patch_le16(out, at + 2, static_cast<uint32_t>(out->size() - at));
}

// The security text of Standard RDP Security.
const char* standard_security_text(uint32_t method, uint32_t level) {
  if (method == kEncryptionNone) return "Standard RDP Security, not encrypted";
  const bool low = level == kLevelLow;
  switch (method) {
    case kEncryption40Bit: return low ? "Standard RDP Security (RC4 40-bit, only what this computer sends)" : "Standard RDP Security (RC4 40-bit)";
    case kEncryption56Bit: return low ? "Standard RDP Security (RC4 56-bit, only what this computer sends)" : "Standard RDP Security (RC4 56-bit)";
    case kEncryption128Bit: return low ? "Standard RDP Security (RC4 128-bit, only what this computer sends)" : "Standard RDP Security (RC4 128-bit)";
    default: return low ? "Standard RDP Security (FIPS: Triple DES, only what this computer sends)" : "Standard RDP Security (FIPS: Triple DES)";
  }
}

uint64_t unix_to_filetime(void* context) {
  const auto* env = static_cast<const SessionEnvironment*>(context);
  const uint64_t seconds = env->unix_seconds ? env->unix_seconds(env->clock_context) : 0;
  return seconds ? (seconds + 11644473600ull) * 10000000ull : 0;
}

}  // namespace

// --- per-session state kept out of the header ------------------------------------------------------------------------------------

struct RdpSession::Capabilities {
  bool fast_path_output = false;
  uint16_t input_flags = 0;
  uint16_t server_bpp = 0;
  uint32_t width = 0, height = 0;
  bool large_pointers = false;
  bool bitmap_cache_rev2 = false;   // the server's Bitmap Cache Host Support capability asks for revision 2
  bool rail = false;                // the server sent the Remote Programs capability (MS-RDPERP 2.2.1.1.1) with RAIL_LEVEL_SUPPORTED
  bool window_list = false;         // ... and the Window List capability (2.2.1.1.2) with a level of at least TS_WINDOW_LEVEL_SUPPORTED
};

struct RdpSession::PointerCache {
  explicit PointerCache(allocators::IAllocator& allocator) {
    for (Entry& e : entries) e.pixels = UniquePointer<List<uint32_t>>::make(allocator, allocator);
  }
  struct Entry {
    UniquePointer<List<uint32_t>> pixels;
    uint32_t width = 0, height = 0, hot_x = 0, hot_y = 0;
    bool valid = false;
  };
  Entry entries[kPointerCacheSize];
};

struct RdpSession::Clipboard {
  explicit Clipboard(allocators::IAllocator& allocator) : incoming(allocator), local(allocator) {}
  ByteBuffer incoming;            // a channel message arriving in chunks
  String local;                   // this end's text, given to the server when it asks
  bool have_local = false;
  bool ready = false;             // the server's Monitor Ready came
  bool long_names = false;        // both ends use long format names
  bool asked = false;             // a Format Data Request is out
  uint32_t asked_format = 0;
};

// Standard RDP Security of one connection (MS-RDPBCGR 5.3).
struct RdpSession::StandardSecurity {
  explicit StandardSecurity(allocators::IAllocator& allocator) : certificate(allocator) {}
  uint32_t method = kEncryptionNone, level = kLevelNone;
  uint8_t client_random[kRandomBytes] = {}, server_random[kRandomBytes] = {};
  ByteBuffer certificate;     // as the server sent it
  ServerKey key;
  RdpSecurity crypto;
  bool header = false;        // every slow-path PDU has a security header (encryption is on)
  bool salted = false;        // this end signs with the salted MAC (both ends support it)
  bool license_encrypt = false;   // the server takes encrypted licensing PDUs (SEC_LICENSE_ENCRYPT_CS)
  void reset() {
    method = kEncryptionNone;
    level = kLevelNone;
    for (uint8_t& b : client_random) b = 0;
    for (uint8_t& b : server_random) b = 0;
    certificate.clear();
    crypto.wipe();
    header = salted = license_encrypt = false;
  }
};

// What carries over from one connection to the next: the redirection being followed, the auto-reconnect cookie.
struct RdpSession::Links {
  explicit Links(allocators::IAllocator& allocator) : pending(allocator), active(allocator), targets(allocator), sent_token(allocator) {}
  Redirection pending;        // the Server Redirection PDU just received
  Redirection active;         // the one this connection follows (its routing token, session, credentials)
  bool redirected = false;    // `active` is in use
  List<String> targets;       // the servers to try for it, in order, and the one being tried
  uint64_t target_index = 0;
  AutoReconnectCookie cookie;
  bool reconnecting = false;  // this connection is an attempt of an automatic reconnection
  ByteBuffer sent_token;      // the routing token this connection's X.224 Connection Request carried
};

struct RdpSession::ChannelHost final : rdp::IChannelHost, rdp::IGraphicsOutput, rdp::IWindowOrders {
  explicit ChannelHost(RdpSession& session) : session(session) {}
  RemoteFramebuffer& graphics_framebuffer() override { return session.framebuffer(); }
  void graphics_changed() override { session.notify(); }
  // RemoteApp: the windowing orders and the graphics pipeline's window surfaces go to the settings' model.
  bool window_order(ConstByteView body) override {
    rdp::RemoteApps* apps = session.settings().remote_apps;
    return apps && apps->window_order(body) == rdp::rail::ParseStatus::Ok;
  }
  bool graphics_windows() override { return session.settings().remote_apps != nullptr; }
  bool graphics_window_update(uint64_t window, ArrayView<const uint32_t> pixels, uint32_t pitch, uint32_t width, uint32_t height, uint32_t target_width,
                              uint32_t target_height, const rdp::gfx::Rect& dirty) override {
    rdp::RemoteApps* apps = session.settings().remote_apps;
    return !apps || apps->graphics_window_update(window, pixels, pitch, width, height, target_width, target_height,
                                                 rdp::rail::Rect{dirty.left, dirty.top, dirty.right, dirty.bottom});
  }
  void graphics_window_unmapped(uint64_t window) override {
    if (rdp::RemoteApps* apps = session.settings().remote_apps) apps->graphics_window_unmapped(window);
  }
  allocators::IAllocator& channel_allocator() override { return session.allocator(); }
  bool send_channel(uint16_t channel_id, ConstByteView message) override { return session.send_virtual_channel(channel_id, message); }
  uint64_t channel_now_ms() override { return session.now_ms(); }
  bool channel_fail(SessionError error, StringView detail) override { return session.fail(error, detail); }
  RdpSession& session;
};

RdpSession::RdpSession(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host)
    : RemoteSession(allocator, Protocol::Rdp, environment, host), pdu_buffer_(allocator), decrypted_(allocator), bitmap_(allocator), fragments_(allocator) {}

uint32_t RdpSession::encryption_method() const { return standard_ ? standard_->method : 0; }
uint32_t RdpSession::encryption_level() const { return standard_ ? standard_->level : 0; }

RdpSession::~RdpSession() {
  disconnect();
  wait();
}

UniquePointer<RemoteSession> make_rdp_session(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host) {
  UniquePointer<RdpSession> session = UniquePointer<RdpSession>::make(allocator, allocator, environment, host);
  return UniquePointer<RemoteSession>(util::move(session));
}

const char* RdpSession::error_info_text(uint32_t code) {
  switch (code) {
    case 0x0001: return "An administrator disconnected the session.";
    case 0x0002: return "An administrator signed the user out.";
    case 0x0003: return "The session was idle for too long and was disconnected.";
    case 0x0004: return "The session's time limit was reached.";
    case 0x0005: return "Another user connected to the session.";
    case 0x0006: return "The computer ran out of memory.";
    case 0x0007: return "The computer refused the connection.";
    case 0x0009: return "The user is not allowed to sign in remotely.";
    case 0x000A: return "The computer wants the user name and password typed again.";
    case 0x000B: return "The user disconnected the session from the computer.";
    case 0x000C: return "The user signed out.";
    case 0x000F: return "The session was ended to free resources on the computer.";
    case 0x0010: return "The computer's display driver could not start the session.";
    case 0x0011: return "The computer's display driver failed during the session.";
    case 0x0012: return "The computer's session manager refused the connection.";
    case 0x0016: return "The user's password has expired.";
    case 0x0017: return "The computer is shutting down.";
    case 0x0018: return "The computer is restarting.";
    case 0x0100: case 0x0101: case 0x0102: case 0x0103: case 0x0104: case 0x0105: case 0x0106:
      return "The computer's licensing failed.";
    case 0x0107: return "The computer has no client licences left.";
    case 0x0108: return "The computer's licence server could not be reached.";
    case 0x010A: return "The client's licence was not accepted.";
    case 0x010B: return "The client licence is for another version.";
    default: break;
  }
  if (code >= 0x10C9 && code <= 0x111D) return "The computer found an error in what this program sent.";
  return nullptr;
}

// --- the connection ---------------------------------------------------------------------------------------------------------------

void RdpSession::protocol_main() {
  caps_ = UniquePointer<Capabilities>::make(allocator());
  pointers_ = UniquePointer<PointerCache>::make(allocator(), allocator());
  clipboard_ = UniquePointer<Clipboard>::make(allocator(), allocator());
  bulk_ = UniquePointer<BulkDecompressor>::make(allocator(), allocator());
  channel_bulk_ = UniquePointer<BulkDecompressor>::make(allocator(), allocator());
  surface_ = UniquePointer<SurfaceCommands>::make(allocator(), allocator());
  orders_ = UniquePointer<DrawingOrders>::make(allocator(), allocator());
  standard_ = UniquePointer<StandardSecurity>::make(allocator(), allocator());
  links_ = UniquePointer<Links>::make(allocator(), allocator());
  channel_host_ = UniquePointer<ChannelHost>::make(allocator(), *this);
  if (!caps_ || !pointers_ || !clipboard_ || !bulk_ || !channel_bulk_ || !surface_ || !standard_ || !links_ || !channel_host_ || !orders_) [[unlikely]] {
    fail(SessionError::OutOfMemory);
    return;
  }
  for (const auto& e : pointers_->entries)
    if (!e.pixels) [[unlikely]] {
      fail(SessionError::OutOfMemory);
      return;
    }
  if (settings().remote_apps) orders_->set_window_orders(channel_host_.get());
  // The pictures kept between sessions, in a file named after the server asked for (Rdp/RdpPersistentCache.hpp): only with the system's files.
  if (environment().files) {
    store_ = UniquePointer<PersistentBitmapStore>::make(allocator(), allocator(), *environment().files, settings().host,
                                                        settings().port ? settings().port : uint16_t{3389});
    if (!store_) [[unlikely]] {
      fail(SessionError::OutOfMemory);
      return;
    }
    orders_->set_persistent_store(store_.get());
  }
  uint32_t redirections = 0, attempts = 0;
  for (;;) {
    const Outcome outcome = connect_and_run();
    if (outcome == Outcome::Redirect) {
      // MS-RDPBCGR 2.2.13: the session is on another server (or the same one, reached with the routing token).
      if (ever_activated_) redirections = 0;   // (a session was reached in between: not a loop)
      if (++redirections > kMaxRedirections) [[unlikely]] {
        fail(SessionError::ServerDenied, "The computer sent the session on to another computer too many times.");
        return;
      }
      ++redirection_count_;
      if (!clear_failure() || !apply_redirection()) return;
      attempts = 0;
      continue;
    }
    if (outcome == Outcome::Lost && attempts < kMaxReconnectAttempts) {
      // MS-RDPBCGR 5.5: the connection broke; the session is still on the server, and the cookie gets this end back into it.
      if (ever_activated_) attempts = 0;   // (it was up again after the last attempt: a new series)
      links_->reconnecting = true;
      set_reconnecting(true);
      set_state(SessionState::Reconnecting);
      if (!clear_failure()) return;
      if (!pause_ms(kReconnectDelaysMs[attempts++])) {
        fail(SessionError::Cancelled);
        return;
      }
      ++reconnection_count_;
      continue;
    }
    set_reconnecting(false);
    return;
  }
}

bool RdpSession::reset_connection() {
  selected_protocol_ = 0;
  server_version_ = 0;
  error_info_ = 0;
  user_channel_ = 0;
  io_channel_ = 1003;
  message_channel_ = 0;
  clip_channel_ = 0;
  server_channel_ = 0x03EA;
  share_id_ = 0;
  buttons_ = 0;
  activated_ = deactivated_ = suppressed_ = false;
  ever_activated_ = ultimatum_ = redirect_ = lost_ = false;
  in_fragments_ = false;
  fragments_.clear();
  license_ = UniquePointer<RdpLicensing>();
  standard_->reset();
  bulk_->reset();
  channel_bulk_->reset();
  surface_->reset();
  *caps_ = Capabilities();
  for (auto& e : pointers_->entries) e.valid = false;
  Clipboard& c = *clipboard_;
  c.incoming.clear();
  c.ready = c.long_names = c.asked = false;
  // The channels belong to one connection (their ids, the dynamic channels the server opened, the sound being played): new ones for each.
  multitransport_ = UniquePointer<Multitransport>();   // (before the channels, which it is the tunnels of)
  // So do RemoteApp's windows: the server describes them again on the new connection.
  channels_ = UniquePointer<RdpChannelSet>();
  if (settings().remote_apps) settings().remote_apps->reset();
  channels_ = UniquePointer<RdpChannelSet>::make(allocator(), allocator(), *channel_host_, environment(), settings(), channel_host_.get());
  if (!channels_ || !channels_->initialize()) [[unlikely]] {
    channels_ = UniquePointer<RdpChannelSet>();
    return fail(SessionError::OutOfMemory);
  }
  if (channels_->graphics()) channels_->graphics()->set_persistent_store(store_.get());
  return true;
}

void RdpSession::save_persistent() {
  if (!store_) return;
  List<PersistentBitmapStore::Item> items(allocator());
  GraphicsPipeline* gfx = channels_ ? channels_->graphics() : nullptr;
  if (!orders_->persistent_items(&items) || (gfx && !gfx->persistent_items(&items))) [[unlikely]] return;
  (void)store_->save(items.view(), DrawingOrders::kPersistentLimits);   // (a cache that could not be kept costs only the next session's time)
}

bool RdpSession::network_failure() const {
  const SessionError error = pending_error();
  return error == SessionError::ConnectionLost || error == SessionError::ServerClosed || error == SessionError::Unreachable;
}

RdpSession::Outcome RdpSession::connect_and_run() {
  if (!reset_connection()) return Outcome::Ended;
  // A password refused by CredSSP is asked for again and the connection made anew (CredSSP has no second try on one connection).
  for (uint32_t attempt = 0;; ++attempt) {
    const Step step = connect_secure();
    if (step == Step::Done) break;
    if (step == Step::Downgrade || step == Step::Reconnect) {   // (Standard RDP Security only, or a changed password: a new connection)
      if (!clear_failure()) return Outcome::Ended;
      if (!reset_connection()) return Outcome::Ended;
      continue;
    }
    if (step == Step::Failed) {
      // A target of a redirection that cannot be reached: the next of its addresses.
      Links& l = *links_;
      if (pending_error() == SessionError::Unreachable && l.redirected && l.target_index + 1 < l.targets.count() && !cancelled()) {
        ++l.target_index;
        if (!clear_failure() || !set_target(l.targets[l.target_index].view(), target_port())) [[unlikely]] return Outcome::Ended;
        if (!reset_connection()) return Outcome::Ended;
        continue;
      }
      return l.reconnecting && network_failure() && !cancelled() && l.cookie.valid ? Outcome::Lost : Outcome::Ended;
    }
    if (attempt >= 4) return Outcome::Ended;
    if (!ask_credentials(CredentialFields::DomainUserAndPassword, true) || !clear_failure()) return Outcome::Ended;
    links_->active.flags &= ~(kLbPassword | kLbPasswordIsPkEncrypted);   // (the user's password now, not the one a redirection gave)
    if (!reset_connection()) return Outcome::Ended;
  }
  const bool ok = mcs_connect() && attach_and_join() && security_exchange() && send_client_info() && licensing();
  if (ok) {
    set_state(SessionState::Starting);
    (void)run();
    save_persistent();
  }
  if (redirect_ && !cancelled()) return Outcome::Redirect;
  if (lost_ && !cancelled()) return Outcome::Lost;
  // (an attempt of a reconnection that broke before the session was reached: another attempt)
  if (!ok && links_->reconnecting && network_failure() && !cancelled() && links_->cookie.valid) return Outcome::Lost;
  return Outcome::Ended;
}

RdpSession::Step RdpSession::connect_secure() {
  if (!open_connection()) return Step::Failed;
  bool downgrade = false;
  if (!negotiate(&downgrade)) return downgrade ? Step::Downgrade : Step::Failed;
  if (selected_protocol_ == kProtocolRdp) return Step::Done;   // (Standard RDP Security: the security exchange follows the channel joins)
  if (!start_tls("rdp")) return Step::Failed;
  if (selected_protocol_ == kProtocolHybrid || selected_protocol_ == kProtocolHybridEx) return authenticate_nla();
  if (selected_protocol_ == kProtocolRdstls) return authenticate_rdstls();
  String security(allocator());
  if (security.assign(tls() && tls()->protocol_version() == 0x0304 ? "TLS 1.3" : "TLS 1.2")) set_security(security.view());
  return Step::Done;
}

RdpSession::Step RdpSession::authenticate_rdstls() {
  // MS-RDPBCGR 5.4.5.3: the server's capabilities, the credentials the broker gave, the server's answer.
  set_state(SessionState::Authenticating);
  uint8_t capabilities[kRdstlsCapabilitiesSize];
  if (!read(ByteView(capabilities, sizeof capabilities))) return Step::Failed;
  if (!rdstls_parse_capabilities(ConstByteView(capabilities, sizeof capabilities))) [[unlikely]] {
    fail(SessionError::Protocol, "the RDSTLS capabilities are not valid");
    return Step::Failed;
  }
  const Redirection& r = links_->active;
  StringView user = (r.flags & kLbUserName) ? r.user.view() : credentials().user.view();
  StringView domain = (r.flags & kLbDomain) ? r.domain.view() : credentials().domain.view();
  const uint64_t slash = user.find('\\');
  if (domain.empty() && slash != StringView::npos) {
    domain = user.first(slash);
    user = user.substr(slash + 1);
  }
  ByteBuffer request(allocator());
  if (!rdstls_write_password_request(r, user, domain, &request)) [[unlikely]] {
    fail(SessionError::OutOfMemory);
    return Step::Failed;
  }
  if (!write(request.view())) return Step::Failed;
  uint8_t response[kRdstlsResponseSize];
  if (!read(ByteView(response, sizeof response))) return Step::Failed;
  uint32_t result = 0;
  if (!rdstls_parse_response(ConstByteView(response, sizeof response), &result)) [[unlikely]] {
    fail(SessionError::Protocol, "the RDSTLS answer is not valid");
    return Step::Failed;
  }
  if (result != kRdstlsSuccess) {
    switch (result) {
      case kRdstlsLogonFailure: fail(SessionError::AuthenticationFailed, "The computer the session was sent to did not accept the sign-in it was given."); break;
      case kRdstlsAccessDenied: fail(SessionError::ServerDenied, "The user is not allowed to connect to the computer the session was sent to."); break;
      case kRdstlsInvalidLogonHours: fail(SessionError::ServerDenied, "The user may not sign in at this time."); break;
      case kRdstlsPasswordExpired:
      case kRdstlsPasswordMustChange: fail(SessionError::ServerDenied, "The user's password has expired and must be changed."); break;
      case kRdstlsAccountDisabled: fail(SessionError::ServerDenied, "The user's account is disabled."); break;
      case kRdstlsAccountLockedOut: fail(SessionError::ServerDenied, "The user's account is locked."); break;
      default: fail(SessionError::ServerDenied, "The computer the session was sent to refused the sign-in."); break;
    }
    return Step::Failed;
  }
  String security(allocator());
  if (security.assign(tls() && tls()->protocol_version() == 0x0304 ? "TLS 1.3, RDSTLS" : "TLS 1.2, RDSTLS")) set_security(security.view());
  return Step::Done;
}

bool RdpSession::negotiate(bool* downgrade) {
  *downgrade = false;
  // X.224 Connection Request (2.2.1.1): the routing token a redirection gave, or the cookie with the user name as mstsc sends it; then the
  // RDP Negotiation Request.
  const Links& l = *links_;
  ByteBuffer cr(allocator());
  bool ok = cr.put8(0) /* LI, patched */ && cr.put8(0xE0) && cr.put16(0) && cr.put16(0) && cr.put8(0);
  links_->sent_token.clear();
  if (l.redirected && (l.active.flags & kLbLoadBalanceInfo) && l.active.load_balance_info.size()) {
    const ConstByteView token = l.active.load_balance_info.view();
    ok = ok && cr.append(token);
    const bool terminated = token.size() >= 2 && token[token.size() - 2] == '\r' && token[token.size() - 1] == '\n';
    if (!terminated) ok = ok && cr.put8('\r') && cr.put8('\n');
    ok = ok && links_->sent_token.append(terminated ? token.first(token.size() - 2) : token);
  } else {
    StringView cookie_user = credentials().user.view();
    const uint64_t slash = cookie_user.rfind('\\');
    if (slash != StringView::npos) cookie_user = cookie_user.substr(slash + 1);
    if (!cookie_user.empty()) {
      ok = ok && cr.append(text_bytes("Cookie: mstshash="));
      uint32_t n = 0;
      for (char c : cookie_user) {   // (printable ASCII only: the cookie ends at CR LF)
        if (n++ >= 9) break;
        ok = ok && cr.put8(static_cast<uint8_t>(c > 0x20 && c < 0x7F ? c : '_'));
      }
      ok = ok && cr.put8('\r') && cr.put8('\n');
    }
  }
  // TLS, CredSSP and CredSSP with the early authorization result; RDSTLS for the encrypted password of a redirection; nothing more (Standard
  // RDP Security) for a server that allows only that. Standard RDP Security is never offered next to the others: a server that can do TLS
  // should not be able to pick the weaker protocol.
  const bool rdstls = l.redirected && (l.active.flags & kLbPassword) && (l.active.flags & kLbPasswordIsPkEncrypted);
  const uint32_t requested = rdp_only_ ? kProtocolRdp : kProtocolSsl | kProtocolHybrid | kProtocolHybridEx | (rdstls ? kProtocolRdstls : 0);
  ok = ok && cr.put8(kNegRequest) && cr.put8(0) && cr.put16(8) && cr.put32(requested);
  if (!ok || cr.size() > 254 || !cr.patch8(0, static_cast<uint8_t>(cr.size() - 1))) [[unlikely]] return fail(SessionError::OutOfMemory);
  ByteBuffer tpkt(allocator());
  if (!tpkt.put8(3) || !tpkt.put8(0) || !put_be16(&tpkt, static_cast<uint32_t>(cr.size() + 4)) || !tpkt.append(cr.view())) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  if (!write(tpkt.view())) return false;

  // X.224 Connection Confirm (2.2.1.2) with the RDP Negotiation Response or Failure.
  uint8_t header[4];
  if (!read(ByteView(header, 4))) return false;
  const uint32_t length = (uint32_t{header[2]} << 8) | header[3];
  if (header[0] != 3 || length < 11 || length > 512) [[unlikely]] return fail(SessionError::Protocol, "not an RDP server");
  pdu_buffer_.clear();
  if (!read_append(&pdu_buffer_, length - 4)) return false;
  ByteReader r(pdu_buffer_.view());
  const uint8_t li = r.u8();
  const uint8_t code = r.u8();
  if (!r.ok() || (code & 0xF0) != 0xD0 || li + 1u > pdu_buffer_.size()) [[unlikely]] return fail(SessionError::Protocol, "not an RDP server");
  if (!r.seek(7) || r.remaining() < 8) {
    // No negotiation data: a server of RDP 4 or 5, which knows only Standard RDP Security (2.2.1.2: "the server MUST NOT send" a response it
    // did not get a request for, and these ignore the request).
    selected_protocol_ = kProtocolRdp;
    return true;
  }
  const uint8_t type = r.u8();
  const uint8_t flags = r.u8();
  extended_client_data_ = (flags & 0x01) != 0;   // EXTENDED_CLIENT_DATA_SUPPORTED: TS_UD_CS_MCS_MSGCHANNEL and TS_UD_CS_MULTITRANSPORT may be sent
  const uint16_t neg_length = r.le16();
  const uint32_t value = r.le32();
  if (!r.ok() || neg_length != 8) [[unlikely]] return fail(SessionError::Protocol, "the negotiation response is not valid");
  if (type == kNegFailure) {
    switch (value) {
      case kSslRequiredByServer: return fail(SessionError::Unsupported, "The computer requires TLS, which it then refused.");
      case kSslNotAllowedByServer:
        // The server allows only Standard RDP Security: connect again offering only it (2.2.1.2.2, 3.1.5.1.1).
        if (!rdp_only_) {
          rdp_only_ = true;
          *downgrade = true;
          return fail(SessionError::Unsupported, "The computer allows only Standard RDP Security.");
        }
        return fail(SessionError::Protocol, "the computer refused Standard RDP Security, which it asked for");
      case kSslCertNotOnServer: return fail(SessionError::Unsupported, "The computer has no certificate for TLS.");
      case kHybridRequiredByServer: return fail(SessionError::Unsupported, "The computer requires Network Level Authentication, which it then refused.");
      case kSslWithUserAuthRequired: return fail(SessionError::Unsupported, "The computer requires TLS with a client certificate, which this program does not support.");
      default: return fail(SessionError::Unsupported, "The computer refused every security protocol offered.");
    }
  }
  if (type != kNegResponse) [[unlikely]] return fail(SessionError::Protocol, "the negotiation response is not valid");
  const bool offered = value == kProtocolRdp ? true : (value & requested) == value && (value == kProtocolSsl || value == kProtocolHybrid || value == kProtocolHybridEx || value == kProtocolRdstls);
  if (!offered) [[unlikely]] return fail(SessionError::Protocol, "the computer chose a security protocol that was not offered");
  selected_protocol_ = value;   // (PROTOCOL_RDP: the server picked Standard RDP Security over what was offered)
  return true;
}

namespace {

// What a refused sign-in's NTSTATUS means, for the status bar.
const char* logon_status_text(uint32_t status) {
  return status == 0xC0000071 || status == 0xC0000224 ? "The user's password has expired and must be changed."
         : status == 0xC0000234                        ? "The user's account is locked."
         : status == 0xC0000072                        ? "The user's account is disabled."
         : status == 0xC000006F || status == 0xC0000070 ? "The user may not sign in at this time or from this computer."
         : status == 0xC0000193                        ? "The user's account has expired."
                                                       : "The computer refused the sign-in.";
}

// STATUS_PASSWORD_EXPIRED, STATUS_PASSWORD_MUST_CHANGE: the password is right but must be changed first.
bool password_expired(uint32_t status) { return status == 0xC0000071 || status == 0xC0000224; }

}  // namespace

RdpSession::Step RdpSession::authenticate_nla() {
  set_state(SessionState::Authenticating);
  // NLA needs the password before anything else happens.
  if (credentials().user.empty() || credentials().password.empty()) {
    if (!ask_credentials(CredentialFields::DomainUserAndPassword, false)) return Step::Failed;
  }
  const ConstByteView key = CredSspClient::subject_public_key(server_certificate());
  if (key.empty()) [[unlikely]] {
    fail(SessionError::Tls, "the computer's certificate has no public key that can be used");
    return Step::Failed;
  }
  CredSspClient credssp(allocator(), *environment().random, &unix_to_filetime, const_cast<SessionEnvironment*>(&environment()));
  // Kerberos first where the domain's KDCs can be reached (the tickets are kept for the session's later connections), else NTLM.
  if (!kerberos_tickets_) kerberos_tickets_ = UniquePointer<kerberos::TicketCache>::make(allocator(), allocator());
  kerberos::ServerKdcTransport kdc(*environment().network, [](void* self) { return static_cast<RdpSession*>(self)->cancelled(); }, this);
  if (kerberos_tickets_ && environment().unix_seconds)
    credssp.set_kerberos(&kdc, kerberos_tickets_.get(), settings().host, environment().unix_seconds, environment().clock_context);
  // The user and domain as typed: CredSSP reads "DOMAIN\user" and "user@domain" for Kerberos and for NTLM each their own way.
  NtlmCredentials typed{credentials().user.view(), credentials().domain.view(), credentials().password.view()};
  ByteBuffer out(allocator()), in(allocator());
  if (!credssp.start(typed, settings().client_name, key, &out)) [[unlikely]] {
    if (credssp.error() == CredSspError::LogonFailed) {   // the domain's KDC refused the password
      if (password_expired(credssp.status())) return change_expired_password(credssp.kerberos_status());
      kerberos_tickets_->clear();
      fail(SessionError::AuthenticationFailed);
      return Step::Retry;
    }
    if (credssp.error() == CredSspError::ServerError) {
      fail(SessionError::ServerDenied, logon_status_text(credssp.status()));
      return Step::Failed;
    }
    fail(SessionError::OutOfMemory);
    return Step::Failed;
  }
  bool sent_authenticate = false;
  for (uint32_t round = 0; round < 8; ++round) {
    if (out.size()) {
      if (!write(out.view())) return Step::Failed;
      sent_authenticate = round >= 1;
      out.clear();
    }
    in.clear();
    if (!read_tsrequest(&in)) {
      // A server of CredSSP version 2 refuses a password by closing the connection.
      if (sent_authenticate && pending_error() == SessionError::ServerClosed) {
        fail(SessionError::AuthenticationFailed);
        return Step::Retry;
      }
      return Step::Failed;
    }
    const CredSspResult result = credssp.receive(in.view(), &out);
    if (result == CredSspResult::Continue) continue;
    if (result == CredSspResult::Failed) {
      switch (credssp.error()) {
        case CredSspError::LogonFailed:
          if (password_expired(credssp.status())) return change_expired_password(credssp.kerberos_status());
          if (credssp.kerberos_status() == kerberos::KrbStatus::ArmorRequired) {
            fail(SessionError::ServerDenied, "The domain takes only armored (FAST) Kerberos sign-ins, which need a domain-joined computer, and NTLM was refused.");
            return Step::Failed;
          }
          if (kerberos_tickets_) kerberos_tickets_->clear();
          fail(SessionError::AuthenticationFailed);
          return Step::Retry;
        case CredSspError::BadServerKey:
          fail(SessionError::IdentityRejected, "The computer's answer does not match its certificate: another computer may be in between.");
          return Step::Failed;
        case CredSspError::OutOfMemory:
          fail(SessionError::OutOfMemory);
          return Step::Failed;
        case CredSspError::ServerError:
          fail(SessionError::ServerDenied, logon_status_text(credssp.status()));
          return Step::Failed;
        case CredSspError::Kerberos:
          fail(SessionError::Protocol, "the computer did not accept the Kerberos sign-in");
          return Step::Failed;
        default:
          fail(SessionError::Protocol, "the Network Level Authentication messages are not valid");
          return Step::Failed;
      }
    }
    // Done: the last TSRequest (the credentials) goes out.
    if (out.size() && !write(out.view())) return Step::Failed;
    if (selected_protocol_ == kProtocolHybridEx) {   // 2.2.10.2 Early User Authorization Result
      uint32_t authorization = 0;
      if (!read_le32(&authorization)) return Step::Failed;
      if (authorization != 0) {
        fail(SessionError::ServerDenied, "The user is not allowed to connect to this computer remotely.");
        return Step::Failed;
      }
    }
    String security(allocator());
    if (security.assign(tls() && tls()->protocol_version() == 0x0304 ? "TLS 1.3, Network Level Authentication" : "TLS 1.2, Network Level Authentication"))
      set_security(security.view());
    return Step::Done;
  }
  fail(SessionError::Protocol, "the Network Level Authentication went on too long");
  return Step::Failed;
}

bool RdpSession::read_tsrequest(ByteBuffer* out) {
  // The DER header first (a SEQUENCE and its length, at most 6 bytes), then the rest.
  for (uint32_t i = 0; i < 6; ++i) {
    if (!read_append(out, 1)) return false;
    const uint64_t size = CredSspClient::tsrequest_size(out->view());
    if (size == ~uint64_t{0}) [[unlikely]] return fail(SessionError::Protocol, "the Network Level Authentication messages are not valid");
    if (size) {
      if (size < out->size()) [[unlikely]] return fail(SessionError::Protocol);
      return read_append(out, size - out->size());
    }
  }
  return fail(SessionError::Protocol, "the Network Level Authentication messages are not valid");
}

bool RdpSession::send_x224(ConstByteView payload) {
  ByteBuffer pdu(allocator());
  const uint64_t length = payload.size() + 7;
  if (length > 0xFFFF) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (!pdu.put8(3) || !pdu.put8(0) || !put_be16(&pdu, static_cast<uint32_t>(length)) || !pdu.put8(2) || !pdu.put8(0xF0) || !pdu.put8(0x80) ||
      !pdu.append(payload)) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  return write(pdu.view());
}

bool RdpSession::mcs_connect() {
  set_state(SessionState::Starting);
  const SessionSettings& s = settings();
  uint32_t width = s.width < 200 ? 200 : s.width > kMaxBitmapSide ? kMaxBitmapSide : s.width;
  uint32_t height = s.height < 200 ? 200 : s.height > kMaxBitmapSide ? kMaxBitmapSide : s.height;
  width &= ~3u;   // (servers want a width that is a multiple of 4)
  const uint8_t depth = s.color_depth;
  const uint16_t high_color = depth >= 24 ? 24 : depth == 16 ? 16 : depth == 15 ? 15 : depth == 8 ? 8 : 24;

  // Auto-detection and the UDP tunnels, for this connection (the server's flags come in its data).
  multitransport_ = UniquePointer<Multitransport>();
  if (extended_client_data_) {
    MultitransportConfig mc;
    mc.stack = network_stack();
    mc.server = peer_address();
    mc.port = peer_port();
    mc.random = environment().random;
    multitransport_ = UniquePointer<Multitransport>::make(allocator(), allocator(), static_cast<IMultitransportHost&>(*this), mc);
    if (!multitransport_) [[unlikely]] return fail(SessionError::OutOfMemory);
    if (DynamicChannels* dynamic = channels_->dynamic()) dynamic->set_tunnels(multitransport_.get());
  }
  heartbeat_period_ = heartbeat_missed_ = 0;

  // The client data blocks (2.2.1.3).
  ByteBuffer blocks(allocator());
  bool ok = true;
  {   // TS_UD_CS_CORE
    const uint64_t at = blocks.size();
    ok = ok && blocks.put16(0xC001) && blocks.put16(0) && blocks.put32(0x00080004) /* RDP 5.0 and later */ && blocks.put16(width) && blocks.put16(height) &&
         blocks.put16(0xCA01) /* RNS_UD_COLOR_8BPP */ && blocks.put16(0xAA03) /* RNS_UD_SAS_DEL */ && blocks.put32(s.keyboard_layout) && blocks.put32(2600) &&
         put_utf16_field(&blocks, s.client_name, 32) && blocks.put32(4) /* IBM enhanced (101- or 102-key) */ && blocks.put32(0) && blocks.put32(12) &&
         blocks.put_zeros(64) /* imeFileName */ && blocks.put16(0xCA01) && blocks.put16(1) /* clientProductId */ && blocks.put32(0) && blocks.put16(high_color) &&
         blocks.put16(0x000F) /* 24, 16, 15 and 32 bits per pixel */ &&
         blocks.put16(0x0001 /* SUPPORT_ERRINFO_PDU */ | (depth == 32 ? 0x0002 /* WANT_32BPP_SESSION */ : 0) | 0x0020 /* VALID_CONNECTION_TYPE */ |
                      0x0080 /* SUPPORT_NETCHAR_AUTODETECT */ | (channels_->offers_graphics() ? 0x0100 /* SUPPORT_DYNVC_GFX_PROTOCOL */ : 0) |
                      0x0400 /* SUPPORT_HEARTBEAT_PDU */) &&
         blocks.put_zeros(64) /* clientDigProductId */ && blocks.put8(7) /* CONNECTION_TYPE_AUTODETECT */ && blocks.put8(0) && blocks.put32(selected_protocol_);
    ok = ok && patch_le16(&blocks, at + 2, static_cast<uint32_t>(blocks.size() - at));
  }
  // TS_UD_CS_CLUSTER: redirection supported (version 6), and the session a redirection named; TS_UD_CS_SEC: the Standard RDP Security methods
  // when the server picked it (with TLS none: TLS protects the connection).
  const Links& l = *links_;
  const bool session = l.redirected && l.active.session_id != 0;
  ok = ok && blocks.put16(0xC004) && blocks.put16(12) && blocks.put32(kRedirectionSupported | kRedirectionVersion6 | (session ? kRedirectedSessionIdValid : 0)) &&
       blocks.put32(session ? l.active.session_id : 0);
  ok = ok && blocks.put16(0xC002) && blocks.put16(12) && blocks.put32(selected_protocol_ == kProtocolRdp ? kEncryptionAll : 0) && blocks.put32(0);
  {   // TS_UD_CS_NET: the static channels, the clipboard's first (CHANNEL_DEF: an 8-byte name, the options)
    const bool clip = s.clipboard && !s.view_only;
    const uint32_t count = (clip ? 1 : 0) + channels_->static_count();
    if (count) {
      ok = ok && blocks.put16(0xC003) && blocks.put16(8 + 12 * count) && blocks.put32(count);
      if (clip) ok = ok && blocks.append(text_bytes("cliprdr")) && blocks.put8(0) && blocks.put32(kClipChannelOptions);
      for (uint32_t i = 0; i < channels_->static_count(); ++i) {
        uint8_t name[8] = {};
        const StringView n(channels_->static_name(i));
        for (uint64_t k = 0; k < n.size() && k < 7; ++k) name[k] = static_cast<uint8_t>(n[k]);
        ok = ok && blocks.append(ConstByteView(name, sizeof name)) && blocks.put32(channels_->static_options(i));
      }
    }
  }
  // TS_UD_CS_MCS_MSGCHANNEL (the message channel: multitransport, auto-detection, heartbeats) and TS_UD_CS_MULTITRANSPORT (the UDP
  // tunnels, with Soft-Sync; only over TLS, whose certificate the tunnels' must match), to a server that takes them.
  if (extended_client_data_) {
    ok = ok && blocks.put16(0xC006) && blocks.put16(8) && blocks.put32(0);
    if (selected_protocol_ != kProtocolRdp && network_stack() && environment().random)
      ok = ok && blocks.put16(0xC00A) && blocks.put16(8) && blocks.put32(Multitransport::kOfferedFlags);
  }
  // The GCC Conference Create Request (T.124) around them, as PER.
  ByteBuffer ccr(allocator());
  static const uint8_t kCcrHead[] = {0x00, 0x08, 0x00, 0x10, 0x00, 0x01, 0xC0, 0x00, 'D', 'u', 'c', 'a'};
  ok = ok && ccr.append(ConstByteView(kCcrHead, sizeof kCcrHead)) && per_length(&ccr, blocks.size()) && ccr.append(blocks.view());
  ByteBuffer gcc(allocator());
  static const uint8_t kT124[] = {0x00, 0x05, 0x00, 0x14, 0x7C, 0x00, 0x01};
  ok = ok && gcc.append(ConstByteView(kT124, sizeof kT124)) && per_length(&gcc, ccr.size()) && gcc.append(ccr.view());

  // MCS Connect Initial (T.125), BER.
  ByteBuffer body(allocator());
  static const uint32_t kTarget[8] = {34, 2, 0, 1, 0, 1, 0xFFFF, 2}, kMinimum[8] = {1, 1, 1, 1, 0, 1, 0x420, 2}, kMaximum[8] = {0xFFFF, 0xFC17, 0xFFFF, 1, 0, 1, 0xFFFF, 2};
  static const uint8_t kSelectors[] = {0x04, 0x01, 0x01, 0x04, 0x01, 0x01, 0x01, 0x01, 0xFF};
  ok = ok && body.append(ConstByteView(kSelectors, sizeof kSelectors)) && domain_parameters(&body, kTarget) && domain_parameters(&body, kMinimum) &&
       domain_parameters(&body, kMaximum) && ber_wrap(&body, 0x04, gcc.view());
  ByteBuffer initial(allocator());
  ok = ok && initial.put8(0x7F) && initial.put8(0x65) && ber_length(&initial, body.size()) && initial.append(body.view());
  if (!ok) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (!send_x224(initial.view())) return false;

  // MCS Connect Response.
  Pdu pdu;
  if (!read_pdu(&pdu, false)) return false;
  if (pdu.fast_path) [[unlikely]] return fail(SessionError::Protocol, "no MCS Connect Response");
  return parse_connect_response(pdu.data);
}

bool RdpSession::parse_connect_response(ConstByteView data) {
  ByteReader r(data);
  uint32_t tag = 0;
  uint64_t length = 0;
  if (!ber_read_header(r, &tag, &length) || tag != 0x7F66) [[unlikely]] return fail(SessionError::Protocol, "no MCS Connect Response");
  ByteReader body(r.take(length));
  // result (ENUMERATED), calledConnectId (INTEGER), domainParameters (SEQUENCE), userData (OCTET STRING)
  if (!ber_read_header(body, &tag, &length) || tag != 0x0A || length != 1) [[unlikely]] return fail(SessionError::Protocol);
  const uint8_t result = body.u8();
  if (result != 0) return fail(SessionError::ServerDenied, "The computer refused the MCS connection.");
  if (!ber_read_header(body, &tag, &length) || tag != 0x02 || !body.skip(length)) [[unlikely]] return fail(SessionError::Protocol);
  if (!ber_read_header(body, &tag, &length) || tag != 0x30 || !body.skip(length)) [[unlikely]] return fail(SessionError::Protocol);
  if (!ber_read_header(body, &tag, &length) || tag != 0x04) [[unlikely]] return fail(SessionError::Protocol);
  ByteReader gcc(body.take(length));
  // GCC Conference Create Response (PER): ConnectData (the T.124 key), ConnectGCCPDU (choice, nodeID, tag, result, the user data set with
  // the "McDn" H.221 key) and the server data blocks.
  uint32_t n = 0;
  if (gcc.u8() != 0x00 || gcc.u8() != 0x05 || !gcc.skip(5) || !read_per_length(gcc, &n)) [[unlikely]] return fail(SessionError::Protocol, "the GCC response is not valid");
  if (gcc.u8() != 0x14 || !gcc.skip(2) /* nodeID */) [[unlikely]] return fail(SessionError::Protocol, "the GCC response is not valid");
  const uint8_t tag_length = gcc.u8();
  if (tag_length > 4 || !gcc.skip(tag_length) || !gcc.skip(1) /* result */ || gcc.u8() != 1 /* one set */ || gcc.u8() != 0xC0) [[unlikely]]
    return fail(SessionError::Protocol, "the GCC response is not valid");
  const uint8_t key_length = gcc.u8();   // (an octet string of at least 4)
  const ConstByteView key = gcc.take(uint64_t{key_length} + 4);
  if (!gcc.ok() || key.size() != 4 || key[0] != 'M' || key[1] != 'c' || key[2] != 'D' || key[3] != 'n') [[unlikely]]
    return fail(SessionError::Protocol, "the GCC response is not valid");
  if (!read_per_length(gcc, &n) || n > gcc.remaining()) [[unlikely]] return fail(SessionError::Protocol, "the GCC response is not valid");
  return parse_server_data(gcc.take(n));
}

bool RdpSession::parse_server_security(ByteReader& b, uint32_t method, uint32_t level) {
  StandardSecurity& s = *standard_;
  const bool known = method == kEncryptionNone || method == kEncryption40Bit || method == kEncryption56Bit || method == kEncryption128Bit || method == kEncryptionFips;
  if (!known || level > kLevelFips || (method == kEncryptionNone) != (level == kLevelNone) || (level == kLevelFips && method != kEncryptionFips)) [[unlikely]]
    return fail(SessionError::Protocol, "the computer chose a Standard RDP Security encryption that was not offered");
  s.method = method;
  s.level = level;
  if (method == kEncryptionNone) return true;   // (no random and no certificate follow)
  const uint32_t random_length = b.le32(), certificate_length = b.le32();
  if (!b.ok() || random_length != kRandomBytes || certificate_length == 0) [[unlikely]] return fail(SessionError::Protocol, "the server security data is not valid");
  const bool got_random = b.read_into(ByteView(s.server_random, kRandomBytes));
  const ConstByteView certificate = b.take(certificate_length);
  if (!got_random || !b.ok()) [[unlikely]] return fail(SessionError::Protocol, "the server security data is not valid");
  s.certificate.clear();
  if (!s.certificate.append(certificate)) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (!parse_server_certificate(s.certificate.view(), &s.key)) [[unlikely]] return fail(SessionError::Protocol, "the computer's Standard RDP Security certificate is not valid");
  return true;
}

bool RdpSession::parse_server_data(ConstByteView blocks) {
  ByteReader r(blocks);
  bool core = false, net = false, security = false;
  while (r.remaining() >= 4) {
    const uint16_t type = r.le16();
    const uint16_t length = r.le16();
    if (length < 4 || length - 4u > r.remaining()) [[unlikely]] return fail(SessionError::Protocol, "the server data is not valid");
    ByteReader b(r.take(length - 4u));
    switch (type) {
      case 0x0C01:   // SC_CORE
        server_version_ = b.le32();
        core = b.ok();
        break;
      case 0x0C02: {   // SC_SECURITY (2.2.1.4.3)
        const uint32_t method = b.le32();
        const uint32_t level = b.le32();
        if (!b.ok()) [[unlikely]] return fail(SessionError::Protocol, "the server security data is not valid");
        if (selected_protocol_ != kProtocolRdp) {   // (with TLS there is no Standard RDP Security)
          if (method != 0 || level != 0) [[unlikely]] return fail(SessionError::Protocol, "the computer wants Standard RDP Security encryption on top of TLS");
          break;
        }
        if (!parse_server_security(b, method, level)) return false;
        security = true;
        break;
      }
      case 0x0C03: {   // SC_NET: the I/O channel and the static channels' numbers, in the order they were asked for
        io_channel_ = b.le16();
        const uint16_t count = b.le16();
        if (!b.ok() || count > 31) [[unlikely]] return fail(SessionError::Protocol, "the server data is not valid");
        for (uint16_t i = 0; i < count; ++i) {
          const uint16_t id = b.le16();
          const bool clip = settings().clipboard && !settings().view_only;
          if (i == 0 && clip) clip_channel_ = id;
          else channels_->set_static_id(i - (clip ? 1 : 0), id);
        }
        net = b.ok();
        break;
      }
      case 0x0C04:   // SC_MCS_MSGCHANNEL
        message_channel_ = b.le16();
        break;
      case 0x0C08:   // SC_MULTITRANSPORT
        if (multitransport_) multitransport_->set_server_flags(b.le32());
        break;
      default:   // (later blocks: nothing to do)
        break;
    }
  }
  if (!core || !net || (selected_protocol_ == kProtocolRdp && !security)) [[unlikely]] return fail(SessionError::Protocol, "the server data is incomplete");
  return true;
}

bool RdpSession::security_exchange() {
  // MS-RDPBCGR 5.3.4: the client random, encrypted with the server's key, and then the session keys from both randoms.
  if (selected_protocol_ != kProtocolRdp) return true;
  StandardSecurity& s = *standard_;
  if (s.method == kEncryptionNone) {   // (the server encrypts nothing and sent no key: nothing to exchange)
    set_security(standard_security_text(s.method, s.level));
    return true;
  }
  // Nothing vouches for the key: the user is asked, as for a certificate nobody vouches for, unless it is known.
  uint8_t fingerprint[32];
  server_key_fingerprint(s.key, fingerprint);
  // (remembered apart from the TLS certificate of the same server: the two are different keys, and one is not a change of the other)
  if (!confirm_server_key("rdp-rsa", s.certificate.view(), fingerprint)) return false;
  if (!environment().random->fill(ByteView(s.client_random, kRandomBytes))) [[unlikely]] return fail(SessionError::OutOfMemory, "no random numbers");
  ByteBuffer secret(allocator());
  if (!rsa_encrypt_little_endian(s.key, ConstByteView(s.client_random, kRandomBytes), *environment().random, &secret) || secret.size() > 0xFFFF) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  ByteBuffer pdu(allocator());
  if (!pdu.put16(kSecExchangePacket | kSecLicenseEncrypt) || !pdu.put16(0) || !pdu.put32(static_cast<uint32_t>(secret.size())) || !pdu.append(secret.view())) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  if (!send_mcs_raw(io_channel_, pdu.view())) return false;
  if (!s.crypto.establish(s.method, ConstByteView(s.client_random, kRandomBytes), ConstByteView(s.server_random, kRandomBytes))) [[unlikely]]
    return fail(SessionError::Protocol, "the Standard RDP Security keys could not be made");
  s.header = true;
  set_security(standard_security_text(s.method, s.level));
  return true;
}

bool RdpSession::attach_and_join() {
  static const uint8_t kErect[] = {kMcsErectDomainRequest << 2, 0x01, 0x00, 0x01, 0x00};
  static const uint8_t kAttach[] = {kMcsAttachUserRequest << 2};
  if (!send_x224(ConstByteView(kErect, sizeof kErect)) || !send_x224(ConstByteView(kAttach, sizeof kAttach))) return false;
  Pdu pdu;
  if (!read_pdu(&pdu, false)) return false;
  ByteReader r(pdu.data);
  const uint8_t choice = r.u8();
  const uint8_t result = r.u8();
  const uint16_t initiator = r.be16();
  if (pdu.fast_path || !r.ok() || (choice >> 2) != kMcsAttachUserConfirm || !(choice & 0x02)) [[unlikely]] return fail(SessionError::Protocol, "no MCS Attach User Confirm");
  if (result != 0) return fail(SessionError::ServerDenied, "The computer refused the MCS user.");
  user_channel_ = static_cast<uint16_t>(initiator + kMcsUserBase);
  if (!join_channel(user_channel_) || !join_channel(io_channel_)) return false;
  if (message_channel_ && !join_channel(message_channel_)) return false;
  if (clip_channel_ && !join_channel(clip_channel_)) return false;
  for (uint32_t i = 0; i < channels_->static_count(); ++i)
    if (channels_->static_id(i) && !join_channel(channels_->static_id(i))) return false;
  return true;
}

bool RdpSession::join_channel(uint16_t channel) {
  ByteBuffer request(allocator());
  if (!request.put8(kMcsChannelJoinRequest << 2) || !put_be16(&request, user_channel_ - kMcsUserBase) || !put_be16(&request, channel)) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  if (!send_x224(request.view())) return false;
  Pdu pdu;
  if (!read_pdu(&pdu, false)) return false;
  ByteReader r(pdu.data);
  const uint8_t choice = r.u8();
  const uint8_t result = r.u8();
  r.be16();   // initiator
  const uint16_t requested = r.be16();
  if (pdu.fast_path || !r.ok() || (choice >> 2) != kMcsChannelJoinConfirm || requested != channel) [[unlikely]] return fail(SessionError::Protocol, "no MCS Channel Join Confirm");
  if (result != 0) {
    if (channel == clip_channel_) {   // (the clipboard is a nicety: the session goes on without it)
      clip_channel_ = 0;
      return true;
    }
    if (channels_->owns(channel)) {   // (as are the other channels)
      channels_->joined(channel, false);
      return true;
    }
    return fail(SessionError::ServerDenied, "The computer refused an MCS channel.");
  }
  if (channels_->owns(channel)) channels_->joined(channel, true);
  return true;
}

bool RdpSession::send_mcs(uint16_t channel, ConstByteView payload, uint16_t flags) {
  StandardSecurity& s = *standard_;
  // A licensing PDU is encrypted only when the server said it takes them so (SEC_LICENSE_ENCRYPT_CS).
  const bool encrypt = s.header && (flags != kSecLicensePacket || s.license_encrypt);
  if (!encrypt) {
    if (!flags) return send_mcs_raw(channel, payload);   // (no security header: TLS, or Standard RDP Security without encryption)
    ByteBuffer pdu(allocator());
    if (!pdu.put16(flags) || !pdu.put16(0) || !pdu.append(payload)) [[unlikely]] return fail(SessionError::OutOfMemory);
    return send_mcs_raw(channel, pdu.view());
  }
  // The non-FIPS (2.2.8.1.1.2.2) or FIPS (2.2.8.1.1.2.3) security header, then the data encrypted.
  const bool salted = s.salted && !s.crypto.fips();
  ByteBuffer pdu(allocator());
  bool ok = pdu.put16(flags | kSecEncrypt | (salted ? kSecSecureChecksum : 0)) && pdu.put16(0);
  if (s.crypto.fips()) ok = ok && pdu.put16(0x10) && pdu.put8(1) && pdu.put8(0);
  const uint64_t signature_at = pdu.size();
  ok = ok && pdu.put_zeros(RdpSecurity::kSignatureBytes) && pdu.append(payload);
  uint8_t signature[RdpSecurity::kSignatureBytes];
  uint8_t padding = 0;
  if (!ok || !s.crypto.encrypt(&pdu, signature_at + RdpSecurity::kSignatureBytes, salted, signature, &padding)) [[unlikely]] return fail(SessionError::OutOfMemory);
  for (uint32_t i = 0; i < RdpSecurity::kSignatureBytes; ++i) ok = ok && pdu.patch8(signature_at + i, signature[i]);
  if (s.crypto.fips()) ok = ok && pdu.patch8(7, padding);
  const bool sent = ok && send_mcs_raw(channel, pdu.view());
  pdu.writable_view().fill(0);
  return sent || (!ok && fail(SessionError::OutOfMemory));
}

bool RdpSession::read_security_trailer(ByteReader& r, uint8_t signature[8], uint8_t* padding) {
  *padding = 0;
  if (standard_->crypto.fips()) {   // TS_FIPS_SECURITY_HEADER: length 0x10, version 1, the padding
    const uint16_t length = r.le16();
    const uint8_t version = r.u8();
    *padding = r.u8();
    if (!r.ok() || length != 0x10 || version != 1 || *padding > 7) [[unlikely]] return fail(SessionError::Protocol, "a FIPS security header that is not valid");
  }
  if (!r.read_into(ByteView(signature, RdpSecurity::kSignatureBytes))) [[unlikely]] return fail(SessionError::Protocol, "a security header that is too short");
  return true;
}

bool RdpSession::decrypt_rest(ByteReader& r, const uint8_t signature[8], uint8_t padding, bool salted, ConstByteView* out) {
  decrypted_.clear();
  if (!decrypted_.append(r.rest())) [[unlikely]] return fail(SessionError::OutOfMemory);
  uint64_t length = 0;
  if (!standard_->crypto.decrypt(decrypted_.writable_view(), signature, padding, salted, &length)) [[unlikely]]
    return fail(SessionError::Protocol, "the data from the computer does not match its signature: it was changed on the way, or the keys do not match");
  *out = decrypted_.view().first(length);
  return true;
}

bool RdpSession::unwrap_security(ConstByteView* data, uint16_t* flags) {
  ByteReader r(*data);
  *flags = r.le16();
  r.le16();   // flagsHi
  if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a security header that is too short");
  if (!(*flags & (kSecEncrypt | kSecRedirectionPacket))) {   // (a basic security header: ENCRYPTION_LEVEL_LOW, or a PDU the server sent in the clear)
    *data = r.rest();
    return true;
  }
  uint8_t signature[RdpSecurity::kSignatureBytes];
  uint8_t padding = 0;
  if (!read_security_trailer(r, signature, &padding)) return false;
  return decrypt_rest(r, signature, padding, (*flags & kSecSecureChecksum) != 0, data);
}

bool RdpSession::send_mcs_raw(uint16_t channel, ConstByteView payload) {
  ByteBuffer pdu(allocator());
  if (!pdu.put8(kMcsSendDataRequest << 2) || !put_be16(&pdu, user_channel_ - kMcsUserBase) || !put_be16(&pdu, channel) || !pdu.put8(0x70) ||
      !per_length(&pdu, payload.size()) || !pdu.append(payload)) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  return send_x224(pdu.view());
}

bool RdpSession::send_client_info() {
  // TS_INFO_PACKET (2.2.1.11.1.1) behind a security header that says SEC_INFO_PKT (encrypted with Standard RDP Security).
  const Credentials& c = credentials();
  StringView user = c.user.view(), domain = c.domain.view();
  const uint64_t slash = user.find('\\');
  if (domain.empty() && slash != StringView::npos) {
    domain = user.first(slash);
    user = user.substr(slash + 1);
  }
  // A redirection's password (LB_PASSWORD) goes back as the broker sent it: the password, or a cookie only the target can read.
  const Links& l = *links_;
  const bool cookie = l.redirected && (l.active.flags & kLbPassword) && l.active.password.size() >= 2;
  const bool autologon = cookie || !c.password.empty();
  uint64_t domain_length = 0, user_length = 0, password_length = 0, shell_length = 0, dir_length = 0;
  ByteBuffer d(allocator()), u(allocator()), p(allocator()), sh(allocator()), wd(allocator());
  bool strings_ok = true;
  if (cookie) {
    const ConstByteView blob = l.active.password.view();
    password_length = blob.size() - 2;
    strings_ok = p.append(blob.first(password_length)) && p.put16(0);
  }
  if (!strings_ok || !utf16_with_null(&d, domain, &domain_length) || !utf16_with_null(&u, user, &user_length) ||
      (!cookie && !utf16_with_null(&p, autologon ? c.password.view() : StringView(), &password_length)) ||
      !utf16_with_null(&sh, StringView(), &shell_length) || !utf16_with_null(&wd, StringView(), &dir_length)) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  if (domain_length > 510 || user_length > 510 || password_length > 510) [[unlikely]] return fail(SessionError::Unsupported, "the user name, domain or password is too long");
  const uint32_t flags = 0x00000001 /* INFO_MOUSE */ | 0x00000002 /* DISABLECTRLALTDEL */ | (autologon ? 0x00000008u : 0u) /* AUTOLOGON */ | 0x00000010 /* UNICODE */ |
                         0x00000020 /* MAXIMIZESHELL */ | 0x00000040 /* LOGONNOTIFY */ | 0x00000100 /* ENABLEWINDOWSKEY */ | 0x00020000 /* MOUSE_HAS_WHEEL */ |
                         0x00080000 /* NOAUDIOPLAYBACK (cleared, and AUDIOCAPTURE set, by the channels that play and record) */ | 0x00000080 /* COMPRESSION */ | (bulk::kTypeRdp61 << 9) /* PACKET_COMPR_TYPE_RDP61 */;
  ByteBuffer pdu(allocator());
  bool ok = pdu.put32(0) /* CodePage */ && pdu.put32(channels_->info_flags(flags)) && pdu.put16(static_cast<uint32_t>(domain_length)) &&
            pdu.put16(static_cast<uint32_t>(user_length)) && pdu.put16(static_cast<uint32_t>(password_length)) && pdu.put16(0) && pdu.put16(0) && pdu.append(d.view()) &&
            pdu.append(u.view()) && pdu.append(p.view()) && pdu.append(sh.view()) && pdu.append(wd.view());
  // TS_EXTENDED_INFO_PACKET: the client's address and directory, the time zone (UTC), the performance flags.
  ByteBuffer address(allocator()), directory(allocator());
  uint64_t address_length = 0, directory_length = 0;
  ok = ok && utf16_with_null(&address, "0.0.0.0", &address_length) && utf16_with_null(&directory, "C:\\Windows\\System32\\mstscax.dll", &directory_length);
  ok = ok && pdu.put16(0x0002) /* AF_INET */ && pdu.put16(static_cast<uint32_t>(address.size())) && pdu.append(address.view()) &&
       pdu.put16(static_cast<uint32_t>(directory.size())) && pdu.append(directory.view());
  ok = ok && pdu.put32(0) /* Bias */ && put_utf16_field(&pdu, "Coordinated Universal Time", 64) && pdu.put_zeros(16) && pdu.put32(0) &&
       put_utf16_field(&pdu, "Coordinated Universal Time", 64) && pdu.put_zeros(16) && pdu.put32(0);
  ok = ok && pdu.put32(0) /* clientSessionId */ &&
       pdu.put32(0x00000001 /* DISABLE_WALLPAPER */ | 0x00000002 /* DISABLE_FULLWINDOWDRAG */ | 0x00000004 /* DISABLE_MENUANIMATIONS */ |
                 0x00000080 /* ENABLE_FONT_SMOOTHING */);
  // The auto-reconnect cookie's answer (ARC_CS_PRIVATE_PACKET) on an automatic reconnection: keyed with the cookie, over this connection's
  // client random (zeros when there is none: TLS).
  if (l.reconnecting && l.cookie.valid) {
    static const uint8_t kNoRandom[kRandomBytes] = {};
    const ConstByteView random = standard_->header ? ConstByteView(standard_->client_random, kRandomBytes) : ConstByteView(kNoRandom, kRandomBytes);
    ok = ok && pdu.put16(kArcPacketBytes) && write_arc_client_packet(l.cookie, random, &pdu);
  } else {
    ok = ok && pdu.put16(0) /* cbAutoReconnectCookie */;
  }
  p.writable_view().fill(0);
  if (!ok) [[unlikely]] return fail(SessionError::OutOfMemory);
  const bool sent = send_mcs(io_channel_, pdu.view(), kSecInfoPacket);
  pdu.writable_view().fill(0);   // (the password)
  return sent;
}

bool RdpSession::licensing() {
  license_ = UniquePointer<RdpLicensing>::make(allocator(), allocator(), *environment().random);
  StringView user = credentials().user.view();   // (the user name without a "DOMAIN\\" in front, as in the Client Info PDU)
  const uint64_t slash = user.find('\\');
  if (slash != StringView::npos) user = user.substr(slash + 1);
  if (!license_ || !license_->set_client(user, settings().client_name)) [[unlikely]] return fail(SessionError::OutOfMemory);
  // The licensing PDUs go to license_ (handle_slow_path); it is dropped when licensing is over, or when the server goes on without it.
  for (uint32_t round = 0; license_; ++round) {
    if (round >= 32) [[unlikely]] return fail(SessionError::Licensing, "the licensing exchange went on too long");
    Pdu pdu;
    if (!read_pdu(&pdu, false) || !(pdu.fast_path ? handle_fast_path(pdu) : handle_slow_path(pdu))) return false;
    if (ended()) return false;
  }
  return true;
}

// --- reading PDUs and dispatching them ------------------------------------------------------------------------------------------------

bool RdpSession::read_pdu(Pdu* pdu, bool idle) {
  uint8_t first = 0;
  if (!read_u8(&first, idle)) return false;
  pdu_buffer_.clear();
  if (first == 3) {   // TPKT (slow path): X.224 data, then an MCS PDU
    uint8_t h[3];
    if (!read(ByteView(h, 3))) return false;
    const uint32_t length = (uint32_t{h[1]} << 8) | h[2];
    if (length < 7) [[unlikely]] return fail(SessionError::Protocol, "a TPKT that is too short");
    if (!read_append(&pdu_buffer_, length - 4)) return false;
    const ConstByteView x224 = pdu_buffer_.view();
    if ((x224[1] & 0xF0) == 0x80) return fail(SessionError::ServerClosed);   // X.224 Disconnect Request
    if (x224[0] != 2 || x224[1] != 0xF0) [[unlikely]] return fail(SessionError::Protocol, "an X.224 PDU that is not data");
    pdu->fast_path = false;
    pdu->header = 0;
    pdu->data = x224.subview(3);
    return true;
  }
  if ((first & 0x03) != 0) [[unlikely]] return fail(SessionError::Protocol, "neither a TPKT nor a fast-path PDU");
  uint8_t b1 = 0;
  if (!read_u8(&b1)) return false;
  uint32_t length = b1, header = 2;
  if (b1 & 0x80) {
    uint8_t b2 = 0;
    if (!read_u8(&b2)) return false;
    length = ((b1 & 0x7Fu) << 8) | b2;
    header = 3;
  }
  if (length < header) [[unlikely]] return fail(SessionError::Protocol, "a fast-path PDU that is too short");
  if (!read_append(&pdu_buffer_, length - header)) return false;
  pdu->fast_path = true;
  pdu->header = first;
  pdu->data = pdu_buffer_.view();
  return true;
}

bool RdpSession::handle_slow_path(const Pdu& pdu) {
  ByteReader r(pdu.data);
  const uint8_t choice = r.u8() >> 2;
  if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol);
  if (choice == kMcsDisconnectUltimatum) return disconnect_ultimatum(0);
  if (choice != kMcsSendDataIndication) return true;   // (nothing else is for a client in this state)
  r.be16();   // initiator
  const uint16_t channel = r.be16();
  r.u8();     // dataPriority, segmentation
  uint32_t length = 0;
  if (!read_per_length(r, &length) || length > r.remaining()) [[unlikely]] return fail(SessionError::Protocol, "an MCS PDU that is too short");
  ConstByteView data = r.take(length);
  // Standard RDP Security: every PDU on every channel has a security header, and the encrypted ones must all be decrypted, in order, for the
  // cipher to stay in step.
  uint16_t sec = 0;
  if (standard_->header) {
    if (!unwrap_security(&data, &sec)) return false;
  } else if (channel == io_channel_ && license_) {   // (otherwise only licensing PDUs have one, the basic security header)
    ByteReader s(data);
    const uint16_t f = s.le16();
    s.le16();
    if (s.ok() && (f & kSecLicensePacket)) {
      if (f & kSecEncrypt) [[unlikely]] return fail(SessionError::Protocol, "an encrypted licensing PDU without Standard RDP Security");
      sec = f;
      data = s.rest();
    }
  }
  if (multitransport_) multitransport_->auto_detect().count(AutoDetectPath::MessageChannel, data.size());
  if (channel == message_channel_ && message_channel_) {
    if (!standard_->header) {   // (the message channel's PDUs always have a basic security header, 2.2.15.1)
      ByteReader s(data);
      sec = s.le16();
      s.le16();
      if (!s.ok()) [[unlikely]] return fail(SessionError::Protocol, "a message channel PDU without its security header");
      data = s.rest();
    }
    return handle_message_channel(sec, data);
  }
  if (channel == io_channel_) {
    if (sec & kSecRedirectionPacket) return handle_redirection(data);   // (2.2.13.2.1: the standard security form)
    if (sec & kSecLicensePacket) return handle_license(sec, data);
    if (license_) license_ = UniquePointer<RdpLicensing>();   // (the server went on without licensing)
    return handle_share_control(data);
  }
  if (channel == clip_channel_ && clip_channel_) return handle_virtual_channel(channel, data);
  if (channels_->owns(channel)) {   // (CHANNEL_PDU_HEADER, then the chunk, decompressed in the static channels' shared context)
    ByteReader r(data);
    const uint32_t total = r.le32();
    const uint32_t flags = r.le32();
    if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a virtual channel chunk without its header");
    ConstByteView chunk = r.rest();
    if (!decompress(*channel_bulk_, static_cast<uint8_t>(flags >> 16), &chunk)) return false;
    return channels_->receive(channel, total, flags, chunk);
  }
  return true;   // (the message channel carries auto-detect and heartbeat PDUs, which were not asked for)
}

bool RdpSession::handle_license(uint16_t flags, ConstByteView message) {
  if (!license_) return true;   // (licensing is over: a late PDU says nothing more)
  standard_->license_encrypt = (flags & kSecLicenseEncrypt) != 0;
  ByteBuffer reply(allocator());
  const RdpLicensing::Result result = license_->receive(message, &reply);
  if (result == RdpLicensing::Result::Failed) return fail(SessionError::Licensing, license_->error());
  if (reply.size() && !send_mcs(io_channel_, reply.view(), kSecLicensePacket)) return false;
  if (result == RdpLicensing::Result::Done) license_ = UniquePointer<RdpLicensing>();
  return true;
}

bool RdpSession::handle_share_control(ConstByteView data) {
  ByteReader r(data);
  while (r.remaining() >= 2) {
    uint8_t lo = 0, hi = 0;
    (void)r.peek_u8(0, &lo);
    (void)r.peek_u8(1, &hi);
    const uint16_t total = static_cast<uint16_t>(lo | (hi << 8));
    if (total == 0x8000) {   // a flow PDU (2.2.8.1.1.1.1): not used by RDP
      if (!r.skip(r.remaining() < 8 ? r.remaining() : 8)) [[unlikely]] return fail(SessionError::Protocol);
      continue;
    }
    if (total < 6 || total > r.remaining()) [[unlikely]] return fail(SessionError::Protocol, "a share control PDU of the wrong length");
    ByteReader p(r.take(total));
    p.le16();
    const uint16_t type = p.le16() & 0x0F;
    const uint16_t source = p.le16();
    switch (type) {
      case kPduDemandActive:
        server_channel_ = source;
        if (!process_demand_active(p.rest())) return false;
        break;
      case kPduDeactivateAll:   // the capability exchange starts over (a resize, a reconnection)
        activated_ = false;
        deactivated_ = true;
        set_state(SessionState::Starting);
        break;
      case kPduData: {
        p.le32();   // shareId
        p.u8();
        p.u8();     // streamId
        p.le16();   // uncompressedLength
        const uint8_t type2 = p.u8();
        const uint8_t compressed = p.u8();
        const uint16_t compressed_length = p.le16();   // (with the 18 bytes of the share data header)
        if (!p.ok()) [[unlikely]] return fail(SessionError::Protocol, "a share data PDU that is too short");
        ConstByteView body = p.rest();
        if (compressed & bulk::kCompressed) {
          if (compressed_length < 18 || compressed_length - 18u > body.size()) [[unlikely]] return fail(SessionError::Protocol, "a compressed share data PDU of the wrong length");
          body = body.first(compressed_length - 18u);
        }
        if (!decompress(*bulk_, compressed, &body) || !handle_data_pdu(type2, body)) return false;
        break;
      }
      case kPduServerRedirect:   // 2.2.13.3.1: the enhanced security form, two pad bytes and the packet
        p.le16();
        if (!p.ok()) [[unlikely]] return fail(SessionError::Protocol, "a Server Redirection PDU that is too short");
        return handle_redirection(p.rest());
      default:
        break;
    }
  }
  return true;
}

bool RdpSession::handle_data_pdu(uint8_t type, ConstByteView body) {
  ByteReader r(body);
  switch (type) {
    case kPdu2Update: {
      const uint16_t update = r.le16();
      if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol);
      if (update == kUpdateBitmap) return handle_bitmap_update(body);
      if (update == kUpdatePalette) return handle_palette(body);
      if (update == kUpdateOrders) {   // TS_UPDATE_ORDERS_PDU_DATA: updateType, pad2Octets, numberOrders, pad2Octets, orderData
        r.le16();
        const uint16_t count = r.le16();
        r.le16();
        if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "an orders update that is too short");
        return handle_orders(r.rest(), count);
      }
      return true;   // (synchronize says nothing)
    }
    case kPdu2Pointer: {
      const uint16_t message = r.le16();
      r.le16();
      if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol);
      return handle_pointer(message, r.rest());
    }
    case kPdu2FontMap:   // the last PDU of the server's finalization (2.2.1.22)
      on_activated();
      return true;
    case kPdu2PlaySound:
      ring_bell();
      return true;
    case kPdu2SetErrorInfo:
      error_info_ = r.le32();
      return true;
    case kPdu2SaveSessionInfo:
      return handle_save_session_info(body);
    case kPdu2ArcStatus:   // 2.2.4.1.1: the server did not take the cookie; its sign-in goes on as usual
      links_->cookie.wipe();
      return true;
    case kPdu2Synchronize:
    case kPdu2Control:
    case kPdu2ShutdownDenied:
    case kPdu2SetKeyboardIndicators:
    case kPdu2SetKeyboardImeStatus:
    case kPdu2StatusInfo:
    case kPdu2MonitorLayout:
    default:
      return true;
  }
}

// --- server redirection, the session's information -----------------------------------------------------------------------------

bool RdpSession::handle_redirection(ConstByteView packet) {
  Links& l = *links_;
  const RedirectionParse parsed = parse_redirection_packet(packet, &l.pending);
  if (parsed == RedirectionParse::OutOfMemory) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (parsed != RedirectionParse::Ok) [[unlikely]] return fail(SessionError::Protocol, "the Server Redirection PDU is not valid");
  const Redirection& r = l.pending;
  // A target that wants a smart card to sign in: the sign-in screen there uses the card through the redirected readers (rdpdr's "SCARD"),
  // so the redirection goes on when this computer's readers are offered.
  if ((r.flags & kLbSmartcardLogon) && !(settings().smart_cards && environment().smart_cards))
    return fail(SessionError::Unsupported, "The computer sends the session on to a computer that wants a smart card to sign in; turn on Share Smart Cards to use one.");
  if (r.flags & kLbClientTsvUrl) {
    // 2.2.13.1: the TsvUrl must be the one this end sent in its routing token; another is a server that should not be followed.
    String sent(allocator());
    for (uint8_t b : l.sent_token.view())
      if (!sent.push_back(static_cast<char>(b))) [[unlikely]] return fail(SessionError::OutOfMemory);
    if (l.sent_token.size() == 0 || !sent.view().equals(r.tsv_url.view())) [[unlikely]]
      return fail(SessionError::Protocol, "the computer sent the session on with a TsvUrl that is not the one this program gave");
  }
  if (r.session_id) session_id_ = r.session_id;
  if (r.flags & kLbNoRedirect) {
    // The session is already on the right server: what the packet says (the routing token, the session) is for later connections.
    if (!l.active.assign(r)) [[unlikely]] return fail(SessionError::OutOfMemory);
    l.redirected = true;
    l.targets.clear();
    String here(allocator());
    if (!here.assign(target_host()) || !l.targets.push_back(util::move(here))) [[unlikely]] return fail(SessionError::OutOfMemory);
    l.target_index = 0;
    return true;
  }
  redirect_ = true;
  return false;   // (the connection ends here; protocol_main makes the next one)
}

bool RdpSession::apply_redirection() {
  Links& l = *links_;
  const bool was_tls = selected_protocol_ != kProtocolRdp;
  if (!l.active.assign(l.pending)) [[unlikely]] return fail(SessionError::OutOfMemory);
  l.redirected = true;
  const Redirection& r = l.active;
  // Where to: the address, each of the addresses, the names, or (a routing token alone) the same server; each tried until one answers.
  l.targets.clear();
  l.target_index = 0;
  bool ok = true;
  auto add = [&](StringView host) {
    if (host.empty()) return;
    for (const String& t : l.targets.view())
      if (t.view().equals(host)) return;
    String copy(allocator());
    ok = ok && copy.assign(host) && l.targets.push_back(util::move(copy));
  };
  if (r.flags & kLbTargetNetAddress) add(r.target_address.view());
  if (r.flags & kLbTargetNetAddresses)
    for (const String& a : r.target_addresses.view()) add(a.view());
  if (r.flags & kLbTargetFqdn) add(r.target_fqdn.view());
  if (r.flags & kLbTargetNetbiosName) add(r.target_netbios.view());
  if (l.targets.count() == 0) add(target_host());
  if (!ok || l.targets.count() == 0 || !set_target(l.targets[0].view(), target_port())) [[unlikely]] return fail(SessionError::OutOfMemory);
  // The target's certificate as the broker named it: accepted without a question, but only from a broker whose own identity TLS checked.
  pin_certificate(was_tls && (r.flags & kLbTargetCertificate) ? r.target_certificate.view() : ConstByteView());
  // The credentials the broker gave.
  Credentials& c = credentials();
  if ((r.flags & kLbUserName) && !c.user.assign(r.user.view())) [[unlikely]] return fail(SessionError::OutOfMemory);
  if ((r.flags & kLbDomain) && !c.domain.assign(r.domain.view())) [[unlikely]] return fail(SessionError::OutOfMemory);
  if ((r.flags & kLbPassword) && !(r.flags & kLbPasswordIsPkEncrypted)) {
    // A password in the clear (UTF-16 with its zero) is the password for CredSSP too; anything else is a cookie for the Client Info PDU only.
    const ConstByteView p = r.password.view();
    if (p.size() >= 2 && p.size() % 2 == 0 && p[p.size() - 1] == 0 && p[p.size() - 2] == 0) {
      c.password.wipe();
      if (!util::append_utf8_from_utf16le(&c.password, p.first(p.size() - 2))) [[unlikely]] return fail(SessionError::OutOfMemory);
    }
  }
  rdp_only_ = false;   // (another server: its own negotiation)
  return true;
}

bool RdpSession::handle_save_session_info(ConstByteView body) {
  // 2.2.10.1: the user signed in. The session's identifier, and the cookie for an automatic reconnection.
  LogonInfo info(allocator());
  const LogonInfoParse parsed = parse_save_session_info(body, &info);
  if (parsed == LogonInfoParse::OutOfMemory) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (parsed != LogonInfoParse::Ok) [[unlikely]] return fail(SessionError::Protocol, "the Save Session Info PDU is not valid");
  if (info.has_session_id) session_id_ = info.session_id;
  if (info.has_cookie) links_->cookie = info.cookie;
  info.cookie.wipe();
  return true;
}

// --- the capability exchange and the finalization ----------------------------------------------------------------------------

bool RdpSession::process_demand_active(ConstByteView pdu) {
  ByteReader r(pdu);
  share_id_ = r.le32();
  const uint16_t source_length = r.le16();
  const uint16_t caps_length = r.le16();
  r.skip(source_length);
  ByteReader c(r.take(caps_length));
  const uint16_t count = c.le16();
  c.le16();
  if (!r.ok() || !c.ok()) [[unlikely]] return fail(SessionError::Protocol, "the Demand Active PDU is not valid");
  *caps_ = Capabilities();
  for (uint16_t i = 0; i < count && c.remaining() >= 4; ++i) {
    const uint16_t type = c.le16();
    const uint16_t length = c.le16();
    if (length < 4 || length - 4u > c.remaining()) [[unlikely]] return fail(SessionError::Protocol, "a capability set of the wrong length");
    ByteReader set(c.take(length - 4u));
    switch (type) {
      case kCapGeneral: {
        set.skip(10);
        const uint16_t extra = set.le16();
        caps_->fast_path_output = (extra & kFastPathOutput) != 0 && set.ok();
        standard_->salted = (extra & kEncSaltedChecksum) != 0 && set.ok();   // (this end offers it too: both sign with the salted MAC)
        break;
      }
      case kCapBitmap:
        caps_->server_bpp = set.le16();
        set.skip(6);
        caps_->width = set.le16();
        caps_->height = set.le16();
        if (!set.ok()) caps_->width = caps_->height = 0;
        break;
      case kCapInput:
        caps_->input_flags = set.le16();
        break;
      case kCapLargePointer:
        caps_->large_pointers = (set.le16() & 0x0001) != 0;
        break;
      case DrawingOrders::kCapBitmapCacheHostSupport:   // cacheVersion: TS_BITMAPCACHE_REV2 (1)
        caps_->bitmap_cache_rev2 = set.u8() == 0x01 && set.ok();
        break;
      case rdp::rail::kCapRail:
        caps_->rail = (set.le32() & rdp::rail::kRailLevelSupported) != 0 && set.ok();
        break;
      case rdp::rail::kCapWindow:
        caps_->window_list = set.le32() != 0 && set.ok();
        break;
      default:
        break;
    }
  }
  if (caps_->width == 0 || caps_->height == 0 || caps_->width > kMaxBitmapSide || caps_->height > kMaxBitmapSide) [[unlikely]]
    return fail(SessionError::Protocol, "the server's desktop size is not valid");
  // A RemoteApp program needs a server that runs them (its capabilities) and its channel.
  if (settings().remote_apps && (!caps_->rail || !caps_->window_list)) [[unlikely]]
    return fail(SessionError::Unsupported, "The remote computer does not run RemoteApp programs (it offered no Remote Programs capability).");
  if (settings().remote_apps && (!channels_->rail() || !channels_->rail()->joined())) [[unlikely]]
    return fail(SessionError::Unsupported, "The remote computer did not open the RemoteApp channel.");
  {
    RemoteFramebuffer& fb = framebuffer();
    kernel::ScopedMutex lock(fb.mutex());
    if ((fb.width() != caps_->width || fb.height() != caps_->height) && !fb.resize(caps_->width, caps_->height)) [[unlikely]]
      return fail(SessionError::OutOfMemory);
  }
  notify();
  deactivated_ = false;
  surface_->reset();   // (RemoteFX's header messages come again after a new activation)
  if (!orders_->reset(caps_->server_bpp ? caps_->server_bpp : 32, caps_->bitmap_cache_rev2)) [[unlikely]] return fail(SessionError::OutOfMemory);
  return send_confirm_active() && send_finalization();
}

bool RdpSession::send_confirm_active() {
  const SessionSettings& s = settings();
  ByteBuffer caps(allocator());
  uint32_t count = 0;
  const uint16_t bpp = caps_->server_bpp ? caps_->server_bpp : 32;
  bool ok =
      capability(&caps, kCapGeneral, &count, [&](ByteBuffer* b) {
        return b->put16(0) && b->put16(0) && b->put16(0x0200) && b->put16(0) && b->put16(0) &&
               b->put16(kFastPathOutput | kLongCredentials | kEncSaltedChecksum | kNoBitmapCompressionHeader) && b->put16(0) && b->put16(0) && b->put16(0) &&
               b->put8(1) /* refreshRectSupport */ && b->put8(1) /* suppressOutputSupport */;
      }) &&
      capability(&caps, kCapBitmap, &count, [&](ByteBuffer* b) {
        return b->put16(bpp) && b->put16(1) && b->put16(1) && b->put16(1) && b->put16(caps_->width) && b->put16(caps_->height) && b->put16(0) &&
               b->put16(1) /* desktopResizeFlag */ && b->put16(1) /* bitmapCompressionFlag */ && b->put8(0) &&
               b->put8(0x02 | 0x04 | 0x08) /* DRAW_ALLOW_DYNAMIC_COLOR_FIDELITY | COLOR_SUBSAMPLING | SKIP_ALPHA */ && b->put16(1) && b->put16(0);
      }) &&
      // The drawing orders (Rdp/RdpOrders.hpp) and their caches: revision 2 bitmap caches when the server's Bitmap Cache Host Support asks.
      capability(&caps, kCapOrder, &count, [&](ByteBuffer* b) { return DrawingOrders::write_order_capability(b); }) &&
      (caps_->bitmap_cache_rev2
           ? capability(&caps, DrawingOrders::kCapBitmapCacheRev2, &count,
                        [&](ByteBuffer* b) { return DrawingOrders::write_bitmap_cache_rev2(b, orders_->persistent()); })
           : capability(&caps, kCapBitmapCache, &count, [&](ByteBuffer* b) { return DrawingOrders::write_bitmap_cache(b, bpp); })) &&
      capability(&caps, kCapPointer, &count, [&](ByteBuffer* b) { return b->put16(1) && b->put16(kPointerCacheSize) && b->put16(kPointerCacheSize); }) &&
      capability(&caps, kCapInput, &count, [&](ByteBuffer* b) {
        return b->put16(kInputScancodes | kInputMouseX | kInputFastPath | kInputUnicode | kInputFastPath2 | kInputHorizontalWheel) && b->put16(0) &&
               b->put32(s.keyboard_layout) && b->put32(4) && b->put32(0) && b->put32(12) && b->put_zeros(64);
      }) &&
      capability(&caps, kCapBrush, &count, [&](ByteBuffer* b) { return DrawingOrders::write_brush(b); }) &&
      capability(&caps, kCapGlyphCache, &count, [&](ByteBuffer* b) { return DrawingOrders::write_glyph_cache(b); }) &&
      capability(&caps, kCapOffscreenCache, &count, [&](ByteBuffer* b) { return DrawingOrders::write_offscreen_cache(b); }) &&
      capability(&caps, DrawingOrders::kCapDrawNineGridCache, &count, [&](ByteBuffer* b) { return DrawingOrders::write_draw_nine_grid_cache(b); }) &&
      // GDI+ 1.1 remoting (Rdp/RdpGdiPlus.hpp): the Draw GDI+ orders and their caches, played by the EMF+ player.
      capability(&caps, GdiPlusOrders::kCapDrawGdiPlus, &count, [&](ByteBuffer* b) { return GdiPlusOrders::write_capability(b); }) &&
      capability(&caps, kCapVirtualChannel, &count, [&](ByteBuffer* b) { return b->put32(0x01) /* VCCAPS_COMPR_SC */ && b->put32(kChannelChunk); }) &&
      capability(&caps, kCapSound, &count, [&](ByteBuffer* b) { return b->put16(0x0001) /* SOUND_BEEPS_FLAG */ && b->put16(0); }) &&
      capability(&caps, kCapShare, &count, [&](ByteBuffer* b) { return b->put16(0) && b->put16(0); }) &&
      capability(&caps, kCapFont, &count, [&](ByteBuffer* b) { return b->put16(0x0001) && b->put16(0); }) &&
      capability(&caps, kCapControl, &count, [&](ByteBuffer* b) { return b->put16(0) && b->put16(0) && b->put16(2) && b->put16(2); }) &&
      capability(&caps, kCapActivation, &count, [&](ByteBuffer* b) { return b->put16(0) && b->put16(0) && b->put16(0) && b->put16(0); }) &&
      capability(&caps, kCapColorCache, &count, [&](ByteBuffer* b) { return b->put16(DrawingOrders::kColorTableCacheSize) && b->put16(0); }) &&
      capability(&caps, kCapMultifragment, &count, [&](ByteBuffer* b) {
        const uint64_t frame = uint64_t{caps_->width} * caps_->height * 4 + 0x10000;
        return b->put32(static_cast<uint32_t>(frame > 0x200000 ? frame : 0x200000));
      }) &&
      capability(&caps, kCapLargePointer, &count, [&](ByteBuffer* b) { return b->put16(0x0001) /* 96 x 96 */; }) &&
      capability(&caps, kCapSurfaceCommands, &count, [&](ByteBuffer* b) { return b->put32(SurfaceCommands::kCommandFlags) && b->put32(0); }) &&
      capability(&caps, kCapBitmapCodecs, &count, [&](ByteBuffer* b) { return SurfaceCommands::write_bitmap_codecs(b); }) &&
      // RemoteApp (MS-RDPERP 2.2.1.1.1 and 2.2.1.1.2): what this end runs of it, and the windowing orders with its icon caches.
      (!s.remote_apps || (capability(&caps, rdp::rail::kCapRail, &count, [&](ByteBuffer* b) { return b->put32(rdp::rail::kRailLevelOffered); }) &&
                          capability(&caps, rdp::rail::kCapWindow, &count, [&](ByteBuffer* b) {
                            return b->put32(rdp::rail::kWindowLevelSupportedEx) && b->put8(rdp::rail::kIconCaches) && b->put16(rdp::rail::kIconCacheEntries);
                          })));
  static const char kSource[] = "MSTSC";
  ByteBuffer pdu(allocator());
  ok = ok && pdu.put16(0) && pdu.put16(kPduConfirmActive | kProtocolVersion) && pdu.put16(user_channel_) && pdu.put32(share_id_) && pdu.put16(0x03EA) &&
       pdu.put16(sizeof kSource) && pdu.put16(static_cast<uint32_t>(caps.size() + 4)) && pdu.append(ConstByteView(reinterpret_cast<const uint8_t*>(kSource), sizeof kSource)) &&
       pdu.put16(count) && pdu.put16(0) && pdu.append(caps.view());
  if (!ok || pdu.size() > 0xFFFF || !patch_le16(&pdu, 0, static_cast<uint32_t>(pdu.size()))) [[unlikely]] return fail(SessionError::OutOfMemory);
  return send_mcs(io_channel_, pdu.view());
}

bool RdpSession::send_data_pdu(uint8_t type, ConstByteView body) {
  ByteBuffer pdu(allocator());
  const uint64_t total = 18 + body.size();
  if (total > 0xFFFF) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (!pdu.put16(static_cast<uint32_t>(total)) || !pdu.put16(kPduData | kProtocolVersion) || !pdu.put16(user_channel_) || !pdu.put32(share_id_) || !pdu.put8(0) ||
      !pdu.put8(1) /* STREAM_LOW */ || !pdu.put16(static_cast<uint32_t>(total - 14)) || !pdu.put8(type) || !pdu.put8(0) || !pdu.put16(0) || !pdu.append(body)) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  return send_mcs(io_channel_, pdu.view());
}

bool RdpSession::send_finalization() {
  // Synchronize, Control (Cooperate), Control (Request Control), the Persistent Key List with the revision 2 bitmap caches (the keys of the
  // pictures kept on disk; not in a deactivation-reactivation, 2.2.1.17), Font List (2.2.1.14 - 2.2.1.18).
  const uint8_t sync[] = {1, 0, static_cast<uint8_t>(server_channel_), static_cast<uint8_t>(server_channel_ >> 8)};
  const uint8_t cooperate[] = {4, 0, 0, 0, 0, 0, 0, 0};
  const uint8_t request[] = {1, 0, 0, 0, 0, 0, 0, 0};
  const uint8_t fonts[] = {0, 0, 0, 0, 3, 0, 0x32, 0};
  if (!send_data_pdu(kPdu2Synchronize, ConstByteView(sync, sizeof sync)) || !send_data_pdu(kPdu2Control, ConstByteView(cooperate, sizeof cooperate)) ||
      !send_data_pdu(kPdu2Control, ConstByteView(request, sizeof request)))
    return false;
  if (caps_->bitmap_cache_rev2 && !ever_activated_) {
    if (!orders_->prepare_persistent_keys()) [[unlikely]] return fail(SessionError::OutOfMemory);
    const uint32_t pdus = orders_->persistent_key_pdus();
    for (uint32_t i = 0; i < pdus; ++i) {
      ByteBuffer keys(allocator());
      if (!orders_->write_persistent_key_list(i, &keys)) [[unlikely]] return fail(SessionError::OutOfMemory);
      if (!send_data_pdu(DrawingOrders::kPdu2PersistentKeyList, keys.view())) return false;
    }
  }
  return send_data_pdu(kPdu2FontList, ConstByteView(fonts, sizeof fonts));
}

bool RdpSession::run() {
  for (;;) {
    Pdu pdu;
    if (!read_pdu(&pdu, true)) {
      if (can_reconnect()) {   // (the connection broke: it is made again, back into the same session)
        lost_ = true;
        return false;
      }
      // A server that closes the connection after its error info (a sign-out, another user taking the session) ended the session on purpose.
      if (!cancelled() && pending_error() == SessionError::ServerClosed && (error_info_ != 0 || activated_) && clear_failure()) end_with_error_info();
      if (cancelled()) {
        static const uint8_t kGoodbye[] = {3, 0, 0, 9, 2, 0xF0, 0x80, (kMcsDisconnectUltimatum << 2) | 1, 0x80};   // rn-user-requested
        write_final(ConstByteView(kGoodbye, sizeof kGoodbye));
      }
      return false;
    }
    const bool ok = pdu.fast_path ? handle_fast_path(pdu) : handle_slow_path(pdu);
    if (!ok && !redirect_ && can_reconnect()) lost_ = true;
    if (!ok || ended() || !protocol_poll()) return false;
  }
}

bool RdpSession::can_reconnect() const {
  // 5.5: only a connection that broke - not one the user ended, nor one the server ended with error info or an ultimatum - and only with the
  // server's cookie for a session this end reached.
  return links_->cookie.valid && ever_activated_ && error_info_ == 0 && !ultimatum_ && !cancelled() && network_failure();
}

void RdpSession::on_activated() {
  activated_ = true;
  ever_activated_ = true;
  links_->reconnecting = false;
  set_reconnecting(false);
  set_state(SessionState::Connected);
}

bool RdpSession::handle_message_channel(uint16_t sec, ConstByteView data) {
  constexpr uint16_t kSecTransportReq = 0x0002, kSecAutodetectReq = 0x1000, kSecAutodetectRsp = 0x2000, kSecHeartbeat = 0x4000;
  if (sec & kSecHeartbeat) {   // Heartbeat PDU (2.2.16.1): reserved, period, count1 (warn), count2 (give up)
    ByteReader r(data);
    r.u8();
    const uint8_t period = r.u8();
    r.u8();
    const uint8_t give_up = r.u8();
    if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a heartbeat that is not valid");
    heartbeat_period_ = period;
    heartbeat_missed_ = give_up;
    heartbeat_ms_ = now_ms();
    return true;
  }
  if (!multitransport_) return true;
  if (sec & kSecTransportReq) return multitransport_->handle_request(data, now_ms());
  if (sec & kSecAutodetectReq) {   // (one that does not parse is not answered: the server measures without it)
    ByteBuffer response(allocator());
    if (!multitransport_->auto_detect().handle(data, AutoDetectPath::MessageChannel, now_ms(), &response) || response.size() == 0) return true;
    return send_mcs(message_channel_, response.view(), kSecAutodetectRsp);
  }
  return true;   // (nothing else is for a client)
}

bool RdpSession::mt_send_message_channel(uint16_t flags, ConstByteView payload) {
  return message_channel_ && send_mcs(message_channel_, payload, flags);
}

bool RdpSession::mt_dvc_pdu(uint32_t tunnel_type, ConstByteView pdu) {
  DynamicChannels* dynamic = channels_ ? channels_->dynamic() : nullptr;
  return !dynamic || dynamic->tunnel_message(tunnel_type, pdu);
}

void RdpSession::mt_tunnel_closed(uint32_t tunnel_type) {
  if (DynamicChannels* dynamic = channels_ ? channels_->dynamic() : nullptr) dynamic->tunnel_closed(tunnel_type);
}

bool RdpSession::protocol_poll() {
  if (!channels_) return true;
  uint32_t interval = channels_->poll_interval_ms();
  if (multitransport_) {
    if (!multitransport_->poll(now_ms())) return false;
    const uint32_t mt = multitransport_->poll_interval_ms();
    interval = mt && (!interval || mt < interval) ? mt : interval;
  }
  // The server's heartbeats stopped for count2 periods: the connection is taken to be gone (2.2.16.1).
  if (heartbeat_period_ && heartbeat_missed_ && now_ms() - heartbeat_ms_ > uint64_t{heartbeat_period_} * heartbeat_missed_ * 1000) [[unlikely]]
    return fail(SessionError::ConnectionLost, "the computer stopped sending heartbeats");
  set_poll_interval(interval);
  const bool ok = channels_->poll(now_ms(), activated_, caps_->width, caps_->height);
  __atomic_store_n(&resizable_, channels_->can_resize(), __ATOMIC_RELEASE);
  return ok;
}

// (asked from the window's thread: the answer the session's thread last left)
bool RdpSession::protocol_can_resize() const { return __atomic_load_n(&resizable_, __ATOMIC_ACQUIRE); }

bool RdpSession::disconnect_ultimatum(uint8_t) {
  ultimatum_ = true;
  end_with_error_info();
  return false;
}

void RdpSession::end_with_error_info() {
  const uint32_t code = error_info_;
  if (code == 0 || code == 0x000B || code == 0x000C) {   // (none, or the user disconnected or signed out from the computer)
    finish(code ? error_info_text(code) : StringView());
    return;
  }
  const char* text = error_info_text(code);
  if (text) {
    fail(code >= 0x0100 && code <= 0x010B ? SessionError::Licensing : SessionError::ServerDenied, text);
    return;
  }
  String detail(allocator());
  static const char kHex[] = "0123456789ABCDEF";
  bool ok = detail.assign("The computer ended the session (error 0x");
  for (int shift = 28; shift >= 0; shift -= 4) ok = ok && detail.push_back(kHex[(code >> shift) & 0xF]);
  ok = ok && detail.append(").");
  fail(SessionError::ServerDenied, ok ? detail.view() : StringView());
}

// --- updates -----------------------------------------------------------------------------------------------------------------------

bool RdpSession::handle_fast_path(const Pdu& pdu) {
  ConstByteView updates = pdu.data;
  if (pdu.header & kFastPathEncrypted) {   // (2.2.9.1.2: the FIPS information, the signature, then the updates encrypted)
    if (!standard_->header) [[unlikely]] return fail(SessionError::Protocol, "encrypted fast-path data that was not asked for");
    ByteReader h(pdu.data);
    uint8_t signature[RdpSecurity::kSignatureBytes];
    uint8_t padding = 0;
    if (!read_security_trailer(h, signature, &padding) || !decrypt_rest(h, signature, padding, (pdu.header & kFastPathSecureChecksum) != 0, &updates)) return false;
  }
  ByteReader r(updates);
  while (!r.at_end()) {
    const uint8_t header = r.u8();
    const uint8_t code = header & 0x0F, fragmentation = (header >> 4) & 0x03, compression = header >> 6;
    const uint8_t flags = (compression & 0x02) ? r.u8() : 0;   // FASTPATH_OUTPUT_COMPRESSION_USED: compressionFlags
    const uint16_t size = r.le16();
    ConstByteView data = r.take(size);
    if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a fast-path update that is too short");
    if (!decompress(*bulk_, flags, &data)) return false;   // (each fragment is compressed on its own)
    switch (fragmentation) {
      case kFragmentSingle:
        if (in_fragments_) [[unlikely]] return fail(SessionError::Protocol, "a fast-path update inside another's fragments");
        if (!handle_fast_path_update(code, data)) return false;
        break;
      case kFragmentFirst:
        if (in_fragments_) [[unlikely]] return fail(SessionError::Protocol, "a fast-path update inside another's fragments");
        fragments_.clear();
        if (!fragments_.append(data)) [[unlikely]] return fail(SessionError::OutOfMemory);
        in_fragments_ = true;
        fragment_code_ = code;
        break;
      case kFragmentNext:
      case kFragmentLast:
        if (!in_fragments_ || code != fragment_code_) [[unlikely]] return fail(SessionError::Protocol, "a fast-path fragment without its first part");
        if (data.size() > kMaxReassembly - fragments_.size()) [[unlikely]] return fail(SessionError::Protocol, "a fast-path update that is too large");
        if (!fragments_.append(data)) [[unlikely]] return fail(SessionError::OutOfMemory);
        if (fragmentation == kFragmentLast) {
          in_fragments_ = false;
          if (!handle_fast_path_update(code, fragments_.view())) return false;
        }
        break;
    }
  }
  return true;
}

bool RdpSession::handle_fast_path_update(uint8_t code, ConstByteView data) {
  switch (code) {
    case kFpUpdateBitmap: return handle_bitmap_update(data);
    case kFpUpdatePalette: return handle_palette(data);
    case kFpUpdatePointerNull: hide_cursor(); return true;
    case kFpUpdatePointerDefault: default_cursor(); return true;
    case kFpUpdateColorPointer: return handle_pointer(kPointerColor, data);
    case kFpUpdateCachedPointer: return handle_pointer(kPointerCached, data);
    case kFpUpdatePointer: return handle_pointer(kPointerNew, data);
    case kFpUpdateLargePointer: return handle_pointer(kPointerLarge, data);
    case kFpUpdateSurfaceCommands:
      switch (surface_->handle(data, framebuffer(), palette_)) {
        case SurfaceCommands::Status::Ok:
          if (!activated_) {   // (as for a bitmap update: a server that draws before its Font Map)
            activated_ = true;
            set_state(SessionState::Connected);
          }
          notify();
          return true;
        case SurfaceCommands::Status::OutOfMemory: return fail(SessionError::OutOfMemory);
        default: return fail(SessionError::Protocol, "a surface command from the computer could not be decoded");
      }
    case kFpUpdateOrders: {          // TS_FP_UPDATE_ORDERS: numberOrders, orderData
      ByteReader r(data);
      const uint16_t count = r.le16();
      if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "an orders update that is too short");
      return handle_orders(r.rest(), count);
    }
    case kFpUpdateSynchronize:
    case kFpUpdatePointerPosition:   // (this end's pointer is the user's: it is not moved by the server)
    default:
      return true;
  }
}

bool RdpSession::handle_orders(ConstByteView orders, uint32_t count) {
  const DrawingOrders::Status status = orders_->handle(orders, count, framebuffer(), palette_);
  if (orders_->take_gdiplus_error()) {   // a GDI+ order that could not be drawn: the server is to send bitmaps instead (MS-RDPEGDI 3.2.5.2.4)
    ByteBuffer body(allocator());
    if (!GdiPlusOrders::write_error_pdu(&body)) [[unlikely]] return fail(SessionError::OutOfMemory);
    if (!send_data_pdu(GdiPlusOrders::kPdu2DrawGdiPlusError, body.view())) [[unlikely]] return false;
  }
  switch (status) {
    case DrawingOrders::Status::Ok:
      if (!activated_) {   // (as for a bitmap update: a server that draws before its Font Map)
        activated_ = true;
        set_state(SessionState::Connected);
      }
      notify();
      return true;
    case DrawingOrders::Status::OutOfMemory: return fail(SessionError::OutOfMemory);
    default: return fail(SessionError::Protocol, orders_->failure());
  }
}

bool RdpSession::handle_bitmap_update(ConstByteView data) {
  ByteReader r(data);
  r.le16();   // updateType
  const uint16_t count = r.le16();
  if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a bitmap update that is too short");
  for (uint16_t i = 0; i < count; ++i) {
    const uint16_t left = r.le16(), top = r.le16(), right = r.le16(), bottom = r.le16();
    const uint16_t width = r.le16(), height = r.le16(), bpp = r.le16(), flags = r.le16(), length = r.le16();
    ConstByteView body = r.take(length);
    if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a bitmap update that is too short");
    if (width == 0 || height == 0 || right < left || bottom < top) continue;   // (nothing to draw)
    if ((flags & 0x0001) && !(flags & kNoBitmapCompressionHeader)) {   // TS_CD_HEADER before the data
      if (body.size() < 8) [[unlikely]] return fail(SessionError::Protocol, "a bitmap update that is too short");
      body = body.subview(8);
    }
    bitmap_.clear();
    if (!bitmap_.resize(uint64_t{width} * height)) [[unlikely]] return fail(SessionError::OutOfMemory);
    bool ok;
    if (!(flags & 0x0001)) ok = decode_uncompressed(body, width, height, bpp, palette_, bitmap_.view());
    else if (bpp == 32) ok = decode_planar(body, width, height, bitmap_.view(), allocator());
    else ok = decode_interleaved(body, width, height, bpp, palette_, bitmap_.view(), allocator());
    if (!ok) [[unlikely]] return fail(SessionError::Protocol, "a picture from the computer could not be decoded");
    uint32_t w = right - left + 1u, h = bottom - top + 1u;
    w = w > width ? width : w;
    h = h > height ? height : h;
    RemoteFramebuffer& fb = framebuffer();
    kernel::ScopedMutex lock(fb.mutex());
    (void)fb.put(left, top, w, h, bitmap_.view(), width);
  }
  if (!activated_) {   // (a server that draws before its Font Map: the session is running)
    activated_ = true;
    set_state(SessionState::Connected);
  }
  notify();
  return true;
}

bool RdpSession::handle_palette(ConstByteView data) {
  ByteReader r(data);
  r.le16();
  r.le16();
  const uint32_t count = r.le32();
  if (!r.ok() || count > 256 || r.remaining() < uint64_t{count} * 3) [[unlikely]] return fail(SessionError::Protocol, "a palette update that is not valid");
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t red = r.u8(), green = r.u8(), blue = r.u8();
    palette_[i] = 0xFF000000u | (red << 16) | (green << 8) | blue;
  }
  return true;
}

bool RdpSession::handle_pointer(uint16_t type, ConstByteView data) {
  ByteReader r(data);
  switch (type) {
    case kPointerSystem: {
      const uint32_t which = r.le32();
      if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol);
      if (which == kSystemPointerNull) hide_cursor();
      else if (which == kSystemPointerDefault) default_cursor();
      return true;
    }
    case kPointerPosition:
      return true;
    case kPointerColor:
      return decode_pointer_shape(24, data, false, false);
    case kPointerNew:
      return decode_pointer_shape(0, data, false, true);
    case kPointerLarge:
      return decode_pointer_shape(0, data, true, true);
    case kPointerCached: {
      const uint16_t index = r.le16();
      if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol);
      if (index >= kPointerCacheSize || !pointers_->entries[index].valid) return true;   // (nothing there: keep the pointer as it is)
      const PointerCache::Entry& e = pointers_->entries[index];
      set_cursor(e.pixels->view().data(), e.width, e.height, e.hot_x, e.hot_y);
      return true;
    }
    default:
      return true;
  }
}

bool RdpSession::decode_pointer_shape(uint32_t xor_bpp, ConstByteView data, bool large, bool with_bpp) {
  ByteReader r(data);
  if (with_bpp) xor_bpp = r.le16();
  const uint16_t index = r.le16(), hot_x = r.le16(), hot_y = r.le16(), width = r.le16(), height = r.le16();
  uint32_t and_length, xor_length;
  if (large) {
    and_length = r.le32();
    xor_length = r.le32();
  } else {
    and_length = r.le16();
    xor_length = r.le16();
  }
  const ConstByteView xor_mask = r.take(xor_length), and_mask = r.take(and_length);
  if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a pointer update that is too short");
  if (width == 0 || height == 0) {
    hide_cursor();
    return true;
  }
  if (width > 384 || height > 384) [[unlikely]] return fail(SessionError::Protocol, "a pointer that is too large");
  List<uint32_t> pixels(allocator());
  if (!pixels.resize(uint64_t{width} * height)) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (!decode_pointer(xor_bpp, width, height, xor_mask, and_mask, palette_, pixels.view())) [[unlikely]]
    return fail(SessionError::Protocol, "a pointer from the computer could not be decoded");
  if (index < kPointerCacheSize) {
    PointerCache::Entry& e = pointers_->entries[index];
    e.pixels->clear();
    e.valid = e.pixels->append(pixels.view());
    e.width = width;
    e.height = height;
    e.hot_x = hot_x;
    e.hot_y = hot_y;
  }
  set_cursor(pixels.view().data(), width, height, hot_x, hot_y);
  return true;
}

// --- the clipboard (MS-RDPECLIP over the cliprdr static channel) ----------------------------------------------------------------

bool RdpSession::handle_virtual_channel(uint16_t, ConstByteView data) {
  ByteReader r(data);
  const uint32_t total = r.le32();
  const uint32_t flags = r.le32();
  if (!r.ok()) [[unlikely]] return fail(SessionError::Protocol, "a virtual channel PDU that is too short");
  ConstByteView chunk = r.rest();
  if (!decompress(*channel_bulk_, static_cast<uint8_t>(flags >> 16), &chunk)) return false;   // (CHANNEL_PACKET_* and the type: bits 16 to 23)
  Clipboard& c = *clipboard_;
  if (flags & kChannelFirst) c.incoming.clear();
  if (total > (16u << 20) || chunk.size() > total - c.incoming.size()) {   // (too large, or more than it said: dropped)
    c.incoming.clear();
    return true;
  }
  if (!c.incoming.append(chunk)) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (!(flags & kChannelLast)) return true;
  ByteBuffer message(allocator());
  if (!message.append(c.incoming.view())) [[unlikely]] return fail(SessionError::OutOfMemory);
  c.incoming.clear();
  return handle_clipboard_pdu(message.view());
}

bool RdpSession::decompress(BulkDecompressor& context, uint8_t flags, ConstByteView* data) {
  if (!(flags & (bulk::kCompressed | bulk::kAtFront | bulk::kFlushed))) return true;
  switch (context.decompress(flags, *data, data)) {
    case BulkDecompressor::Status::Ok: return true;
    case BulkDecompressor::Status::OutOfMemory: return fail(SessionError::OutOfMemory);
    case BulkDecompressor::Status::Corrupt:
    default: return fail(SessionError::Protocol, "compressed data that does not decompress");
  }
}

bool RdpSession::send_virtual_channel(uint16_t channel, ConstByteView data) {
  uint64_t done = 0;
  do {
    const uint64_t n = data.size() - done > kChannelChunk ? kChannelChunk : data.size() - done;
    uint32_t flags = kChannelShowProtocol;
    if (done == 0) flags |= kChannelFirst;
    if (done + n == data.size()) flags |= kChannelLast;
    ByteBuffer chunk(allocator());
    if (!chunk.put32(static_cast<uint32_t>(data.size())) || !chunk.put32(flags) || !chunk.append(data.subview(done, n))) [[unlikely]] return fail(SessionError::OutOfMemory);
    if (!send_mcs(channel, chunk.view())) return false;
    done += n;
  } while (done < data.size());
  return true;
}

bool RdpSession::send_clipboard_pdu(uint16_t type, uint16_t flags, ConstByteView body) {
  if (!clip_channel_) return true;
  ByteBuffer pdu(allocator());
  if (!pdu.put16(type) || !pdu.put16(flags) || !pdu.put32(static_cast<uint32_t>(body.size())) || !pdu.append(body)) [[unlikely]] return fail(SessionError::OutOfMemory);
  return send_virtual_channel(clip_channel_, pdu.view());
}

bool RdpSession::send_format_list() {
  ByteBuffer list(allocator());
  if (clipboard_->have_local) {
    // CF_UNICODETEXT; a long format name is an empty string, a short one 32 zero bytes.
    if (!list.put32(kCfUnicodeText) || !(clipboard_->long_names ? list.put16(0) : list.put_zeros(32))) [[unlikely]] return fail(SessionError::OutOfMemory);
  }
  return send_clipboard_pdu(kCbFormatList, 0, list.view());
}

bool RdpSession::send_clipboard(StringView text) {
  if (!clip_channel_) return true;
  Clipboard& c = *clipboard_;
  if (!c.local.assign(text)) [[unlikely]] return fail(SessionError::OutOfMemory);
  c.have_local = true;
  return !c.ready || send_format_list();
}

bool RdpSession::handle_clipboard_pdu(ConstByteView data) {
  Clipboard& c = *clipboard_;
  ByteReader r(data);
  const uint16_t type = r.le16();
  const uint16_t flags = r.le16();
  const uint32_t length = r.le32();
  if (!r.ok() || length > r.remaining()) return true;   // (a clipboard message that is not valid is dropped: the session goes on)
  ByteReader body(r.take(length));
  switch (type) {
    case kCbClipCaps: {
      const uint16_t sets = body.le16();
      body.le16();
      for (uint16_t i = 0; i < sets && body.remaining() >= 4; ++i) {
        const uint16_t set_type = body.le16();
        const uint16_t set_length = body.le16();
        if (set_length < 4 || set_length - 4u > body.remaining()) break;
        ByteReader set(body.take(set_length - 4u));
        if (set_type == 1) {   // CB_CAPSTYPE_GENERAL
          set.le32();
          const uint32_t general = set.le32();
          c.long_names = set.ok() && (general & kCbUseLongFormatNames);
        }
      }
      return true;
    }
    case kCbMonitorReady: {
      // Our capabilities (general: version 2, long format names), then what our clipboard holds.
      const uint8_t caps[] = {1, 0, 0, 0, 1, 0, 12, 0, 2, 0, 0, 0, static_cast<uint8_t>(kCbUseLongFormatNames), 0, 0, 0};
      c.ready = true;
      return send_clipboard_pdu(kCbClipCaps, 0, ConstByteView(caps, sizeof caps)) && send_format_list();
    }
    case kCbFormatList: {
      bool unicode = false, text = false;
      if (c.long_names) {
        while (body.remaining() >= 6) {
          const uint32_t id = body.le32();
          while (body.remaining() >= 2 && body.le16() != 0) {}   // (the name: not needed for the standard formats)
          unicode |= id == kCfUnicodeText;
          text |= id == kCfText || id == kCfOemText;
        }
      } else {
        while (body.remaining() >= 36) {
          const uint32_t id = body.le32();
          body.skip(32);
          unicode |= id == kCfUnicodeText;
          text |= id == kCfText || id == kCfOemText;
        }
      }
      if (!send_clipboard_pdu(kCbFormatListResponse, kCbResponseOk, ConstByteView())) return false;
      if (unicode || text) {
        c.asked = true;
        c.asked_format = unicode ? kCfUnicodeText : kCfText;
        const uint8_t request[] = {static_cast<uint8_t>(c.asked_format), 0, 0, 0};
        return send_clipboard_pdu(kCbFormatDataRequest, 0, ConstByteView(request, sizeof request));
      }
      return true;
    }
    case kCbFormatDataRequest: {
      const uint32_t format = body.le32();
      if (!body.ok() || !c.have_local || (format != kCfUnicodeText && format != kCfText && format != kCfOemText))
        return send_clipboard_pdu(kCbFormatDataResponse, kCbResponseFail, ConstByteView());
      // Line ends as Windows has them (CR LF), and a terminating zero.
      String crlf(allocator());
      bool ok = true;
      for (char ch : c.local.view()) {
        if (ch == '\n' && (crlf.empty() || crlf[crlf.size() - 1] != '\r')) ok = ok && crlf.push_back('\r');
        ok = ok && crlf.push_back(ch);
      }
      ByteBuffer reply(allocator());
      if (format == kCfUnicodeText) {
        ok = ok && util::append_utf16le(&reply, crlf.view()) && reply.put16(0);
      } else {
        for (char ch : crlf.view()) ok = ok && reply.put8(static_cast<uint8_t>(ch) < 0x80 ? static_cast<uint8_t>(ch) : '?');
        ok = ok && reply.put8(0);
      }
      if (!ok) return send_clipboard_pdu(kCbFormatDataResponse, kCbResponseFail, ConstByteView());
      return send_clipboard_pdu(kCbFormatDataResponse, kCbResponseOk, reply.view());
    }
    case kCbFormatDataResponse: {
      if (!c.asked) return true;
      c.asked = false;
      if (!(flags & kCbResponseOk)) return true;
      String text(allocator());
      const ConstByteView bytes = body.rest();
      bool ok = true;
      if (c.asked_format == kCfUnicodeText) {
        uint64_t units = bytes.size() / 2;
        for (uint64_t i = 0; i < units; ++i)
          if (bytes[2 * i] == 0 && bytes[2 * i + 1] == 0) {
            units = i;
            break;
          }
        String raw(allocator());
        ok = util::append_utf8_from_utf16le(&raw, bytes.first(units * 2));
        for (uint64_t i = 0; ok && i < raw.size(); ++i)
          if (!(raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n')) ok = text.push_back(raw[i]);
      } else {
        for (uint64_t i = 0; ok && i < bytes.size() && bytes[i] != 0; ++i) {
          const uint8_t ch = bytes[i];
          if (ch == '\r' && i + 1 < bytes.size() && bytes[i + 1] == '\n') continue;
          ok = text.push_back(ch < 0x80 ? static_cast<char>(ch) : '?');
        }
      }
      if (ok) clipboard_from_server(text.view());
      return true;
    }
    case kCbFileContentsRequest: {   // (no files are offered: whatever is asked for is not there)
      const uint32_t stream = body.le32();
      const uint8_t reply[] = {static_cast<uint8_t>(stream), static_cast<uint8_t>(stream >> 8), static_cast<uint8_t>(stream >> 16), static_cast<uint8_t>(stream >> 24)};
      return send_clipboard_pdu(kCbFileContentsResponse, kCbResponseFail, ConstByteView(reply, sizeof reply));
    }
    case kCbFormatListResponse:
    case kCbTempDirectory:
    case kCbLockClipdata:
    case kCbUnlockClipdata:
    default:
      return true;
  }
}

// --- input ---------------------------------------------------------------------------------------------------------------------------

bool RdpSession::fast_path_input() const { return (caps_->input_flags & (kInputFastPath | kInputFastPath2)) != 0; }

bool RdpSession::send_fast_path_events(ConstByteView events, uint32_t count) {
  // TS_FP_INPUT_PDU (2.2.8.1.2): the header, the length, with Standard RDP Security the FIPS information and the signature, then numEvents
  // (when it does not fit the header) and the events, encrypted.
  StandardSecurity& s = *standard_;
  const bool encrypt = s.header;
  const bool salted = encrypt && s.salted && !s.crypto.fips();
  ByteBuffer body(allocator());
  bool ok = (count < 16 || body.put8(static_cast<uint8_t>(count))) && body.append(events);
  uint8_t signature[RdpSecurity::kSignatureBytes] = {};
  uint8_t padding = 0;
  if (ok && encrypt) ok = s.crypto.encrypt(&body, 0, salted, signature, &padding);
  if (!ok) [[unlikely]] return fail(SessionError::OutOfMemory);
  const uint64_t security = encrypt ? (s.crypto.fips() ? 4 : 0) + RdpSecurity::kSignatureBytes : 0;
  const uint64_t rest = security + body.size();
  const uint64_t total = rest + (rest + 2 < 0x80 ? 2 : 3);
  if (total > 0x7FFF) [[unlikely]] return fail(SessionError::OutOfMemory);
  ByteBuffer pdu(allocator());
  const uint8_t flags = encrypt ? static_cast<uint8_t>(kFastPathEncrypted | (salted ? kFastPathSecureChecksum : 0)) : 0;
  ok = pdu.put8(static_cast<uint8_t>(flags | (count < 16 ? count << 2 : 0)));
  ok = ok && (total < 0x80 ? pdu.put8(static_cast<uint8_t>(total)) : pdu.put8(static_cast<uint8_t>(0x80 | (total >> 8))) && pdu.put8(static_cast<uint8_t>(total)));
  if (encrypt && s.crypto.fips()) ok = ok && pdu.put16(0x10) && pdu.put8(1) && pdu.put8(padding);
  if (encrypt) ok = ok && pdu.append(ConstByteView(signature, sizeof signature));
  ok = ok && pdu.append(body.view());
  if (!ok) [[unlikely]] return fail(SessionError::OutOfMemory);
  return write(pdu.view());
}

bool RdpSession::send_slow_path_events(ConstByteView events, uint32_t count) {
  ByteBuffer body(allocator());
  if (!body.put16(count) || !body.put16(0) || !body.append(events)) [[unlikely]] return fail(SessionError::OutOfMemory);
  return send_data_pdu(kPdu2Input, body.view());
}

bool RdpSession::send_scancode(uint16_t code, bool pressed) {
  if (code == kPauseScancode) {   // E1 1D 45: Control with EXTENDED1, then Num Lock's code
    if (fast_path_input()) {
      const uint8_t release = pressed ? 0 : kFpKeyRelease;
      const uint8_t events[] = {static_cast<uint8_t>((kFpInputScancode << 5) | kFpKeyExtended1 | release), 0x1D, static_cast<uint8_t>((kFpInputScancode << 5) | release), 0x45};
      return send_fast_path_events(ConstByteView(events, sizeof events), 2);
    }
    const uint16_t release = pressed ? 0 : kKbdRelease;
    const uint16_t e1 = kKbdExtended1 | release;
    const uint8_t events[] = {0, 0, 0, 0, kSlowInputScancode, 0, static_cast<uint8_t>(e1), static_cast<uint8_t>(e1 >> 8), 0x1D, 0, 0, 0,
                              0, 0, 0, 0, kSlowInputScancode, 0, static_cast<uint8_t>(release), static_cast<uint8_t>(release >> 8), 0x45, 0, 0, 0};
    return send_slow_path_events(ConstByteView(events, sizeof events), 2);
  }
  const bool extended = (code & kExtendedScancode) != 0;
  const uint8_t key = static_cast<uint8_t>(code);
  if (fast_path_input()) {
    const uint8_t events[] = {static_cast<uint8_t>((kFpInputScancode << 5) | (extended ? kFpKeyExtended : 0) | (pressed ? 0 : kFpKeyRelease)), key};
    return send_fast_path_events(ConstByteView(events, sizeof events), 1);
  }
  const uint16_t flags = static_cast<uint16_t>((extended ? kKbdExtended : 0) | (pressed ? 0 : kKbdRelease));
  const uint8_t events[] = {0, 0, 0, 0, kSlowInputScancode, 0, static_cast<uint8_t>(flags), static_cast<uint8_t>(flags >> 8), key, 0, 0, 0};
  return send_slow_path_events(ConstByteView(events, sizeof events), 1);
}

bool RdpSession::send_mouse(uint16_t flags, int32_t x, int32_t y) {
  const int32_t max_x = caps_->width ? static_cast<int32_t>(caps_->width) - 1 : 0, max_y = caps_->height ? static_cast<int32_t>(caps_->height) - 1 : 0;
  const uint16_t px = static_cast<uint16_t>(x < 0 ? 0 : x > max_x ? max_x : x), py = static_cast<uint16_t>(y < 0 ? 0 : y > max_y ? max_y : y);
  if (fast_path_input()) {
    const uint8_t events[] = {kFpInputMouse << 5, static_cast<uint8_t>(flags), static_cast<uint8_t>(flags >> 8), static_cast<uint8_t>(px), static_cast<uint8_t>(px >> 8),
                              static_cast<uint8_t>(py), static_cast<uint8_t>(py >> 8)};
    return send_fast_path_events(ConstByteView(events, sizeof events), 1);
  }
  const uint8_t events[] = {0, 0, 0, 0, static_cast<uint8_t>(kSlowInputMouse), static_cast<uint8_t>(kSlowInputMouse >> 8), static_cast<uint8_t>(flags), static_cast<uint8_t>(flags >> 8),
                            static_cast<uint8_t>(px), static_cast<uint8_t>(px >> 8), static_cast<uint8_t>(py), static_cast<uint8_t>(py >> 8)};
  return send_slow_path_events(ConstByteView(events, sizeof events), 1);
}

bool RdpSession::send_mouse_x(uint16_t flags, int32_t x, int32_t y) {
  if (!(caps_->input_flags & kInputMouseX)) return true;   // (the server has no extended buttons)
  const int32_t max_x = caps_->width ? static_cast<int32_t>(caps_->width) - 1 : 0, max_y = caps_->height ? static_cast<int32_t>(caps_->height) - 1 : 0;
  const uint16_t px = static_cast<uint16_t>(x < 0 ? 0 : x > max_x ? max_x : x), py = static_cast<uint16_t>(y < 0 ? 0 : y > max_y ? max_y : y);
  if (fast_path_input()) {
    const uint8_t events[] = {kFpInputMouseX << 5, static_cast<uint8_t>(flags), static_cast<uint8_t>(flags >> 8), static_cast<uint8_t>(px), static_cast<uint8_t>(px >> 8),
                              static_cast<uint8_t>(py), static_cast<uint8_t>(py >> 8)};
    return send_fast_path_events(ConstByteView(events, sizeof events), 1);
  }
  const uint8_t events[] = {0, 0, 0, 0, static_cast<uint8_t>(kSlowInputMouseX), static_cast<uint8_t>(kSlowInputMouseX >> 8), static_cast<uint8_t>(flags), static_cast<uint8_t>(flags >> 8),
                            static_cast<uint8_t>(px), static_cast<uint8_t>(px >> 8), static_cast<uint8_t>(py), static_cast<uint8_t>(py >> 8)};
  return send_slow_path_events(ConstByteView(events, sizeof events), 1);
}

bool RdpSession::send_unicode(uint16_t unit, bool pressed) {
  if (fast_path_input()) {
    const uint8_t events[] = {static_cast<uint8_t>((kFpInputUnicode << 5) | (pressed ? 0 : kFpKeyRelease)), static_cast<uint8_t>(unit), static_cast<uint8_t>(unit >> 8)};
    return send_fast_path_events(ConstByteView(events, sizeof events), 1);
  }
  const uint16_t flags = pressed ? 0 : kKbdRelease;
  const uint8_t events[] = {0, 0, 0, 0, kSlowInputUnicode, 0, static_cast<uint8_t>(flags), static_cast<uint8_t>(flags >> 8), static_cast<uint8_t>(unit), static_cast<uint8_t>(unit >> 8), 0, 0};
  return send_slow_path_events(ConstByteView(events, sizeof events), 1);
}

bool RdpSession::send_sync(uint32_t locks) {
  // TS_SYNC_EVENT toggle flags: scroll 1, num 2, caps 4 (the order RemoteSession::sync_locks() gives is caps 1, num 2, scroll 4).
  const uint32_t toggles = ((locks & 1) ? 4u : 0u) | ((locks & 2) ? 2u : 0u) | ((locks & 4) ? 1u : 0u);
  if (fast_path_input()) {
    const uint8_t events[] = {static_cast<uint8_t>((kFpInputSync << 5) | toggles)};
    return send_fast_path_events(ConstByteView(events, sizeof events), 1);
  }
  const uint8_t events[] = {0, 0, 0, 0, kSlowInputSync, 0, 0, 0, static_cast<uint8_t>(toggles), 0, 0, 0};
  return send_slow_path_events(ConstByteView(events, sizeof events), 1);
}

bool RdpSession::send_input(const InputEvent& event) {
  if (!activated_) return true;
  switch (event.kind) {
    case InputEvent::Kind::Key: {
      const uint16_t code = hid_to_scancode(event.usage);
      return code == 0 || send_scancode(code, event.pressed);
    }
    case InputEvent::Kind::Pointer: {
      struct ButtonMap {
        uint8_t mask;
        uint16_t flag;
        bool extended;
      };
      static const ButtonMap kButtons[] = {{button::kLeft, kPtrButton1, false}, {button::kRight, kPtrButton2, false}, {button::kMiddle, kPtrButton3, false},
                                           {button::kBack, kPtrXButton1, true}, {button::kForward, kPtrXButton2, true}};
      const uint8_t changed = static_cast<uint8_t>(event.buttons ^ buttons_);
      if (!changed) return send_mouse(kPtrMove, event.x, event.y);
      for (const ButtonMap& b : kButtons) {
        if (!(changed & b.mask)) continue;
        const bool down = (event.buttons & b.mask) != 0;
        const bool ok = b.extended ? send_mouse_x(static_cast<uint16_t>(b.flag | (down ? kPtrXDown : 0)), event.x, event.y)
                                   : send_mouse(static_cast<uint16_t>(b.flag | (down ? kPtrDown : 0)), event.x, event.y);
        if (!ok) return false;
      }
      buttons_ = event.buttons;
      return true;
    }
    case InputEvent::Kind::Wheel: {
      // One event per click of 120 units (the rotation field is 9 bits with its sign in WHEEL_NEGATIVE).
      const bool horizontal_ok = (caps_->input_flags & kInputHorizontalWheel) != 0;
      for (int32_t i = 0; i < (event.vertical < 0 ? -event.vertical : event.vertical) && i < 32; ++i) {
        const uint16_t flags = event.vertical > 0 ? static_cast<uint16_t>(kPtrWheel | 0x0078) : static_cast<uint16_t>(kPtrWheel | kPtrWheelNegative | 0x0088);
        if (!send_mouse(flags, event.x, event.y)) return false;
      }
      for (int32_t i = 0; horizontal_ok && i < (event.horizontal < 0 ? -event.horizontal : event.horizontal) && i < 32; ++i) {
        const uint16_t flags = event.horizontal > 0 ? static_cast<uint16_t>(kPtrHorizontalWheel | 0x0078) : static_cast<uint16_t>(kPtrHorizontalWheel | kPtrWheelNegative | 0x0088);
        if (!send_mouse(flags, event.x, event.y)) return false;
      }
      return true;
    }
    case InputEvent::Kind::Character: {
      if (!(caps_->input_flags & kInputUnicode)) return true;   // (the server cannot take characters, only keys)
      uint16_t units[2];
      uint32_t count = 1;
      if (event.value >= 0x10000) {
        units[0] = static_cast<uint16_t>(0xD800 + ((event.value - 0x10000) >> 10));
        units[1] = static_cast<uint16_t>(0xDC00 + ((event.value - 0x10000) & 0x3FF));
        count = 2;
      } else {
        units[0] = static_cast<uint16_t>(event.value);
      }
      for (uint32_t i = 0; i < count; ++i)
        if (!send_unicode(units[i], true) || !send_unicode(units[i], false)) return false;
      return true;
    }
    case InputEvent::Kind::CtrlAltDel:
      return send_scancode(0x1D, true) && send_scancode(0x38, true) && send_scancode(kExtendedScancode | 0x53, true) && send_scancode(kExtendedScancode | 0x53, false) &&
             send_scancode(0x38, false) && send_scancode(0x1D, false);
    case InputEvent::Kind::Locks:
      return send_sync(event.value);
    case InputEvent::Kind::Refresh: {
      const uint16_t right = static_cast<uint16_t>(caps_->width ? caps_->width - 1 : 0), bottom = static_cast<uint16_t>(caps_->height ? caps_->height - 1 : 0);
      const uint8_t body[] = {1, 0, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(right), static_cast<uint8_t>(right >> 8), static_cast<uint8_t>(bottom), static_cast<uint8_t>(bottom >> 8)};
      return send_data_pdu(kPdu2RefreshRect, ConstByteView(body, sizeof body));
    }
    case InputEvent::Kind::Visible: {
      const bool visible = event.value != 0;
      if (visible == !suppressed_) return true;
      suppressed_ = !visible;
      const uint16_t right = static_cast<uint16_t>(caps_->width ? caps_->width - 1 : 0), bottom = static_cast<uint16_t>(caps_->height ? caps_->height - 1 : 0);
      if (!visible) {
        const uint8_t body[] = {0, 0, 0, 0};
        return send_data_pdu(kPdu2SuppressOutput, ConstByteView(body, sizeof body));
      }
      const uint8_t body[] = {1, 0, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(right), static_cast<uint8_t>(right >> 8), static_cast<uint8_t>(bottom), static_cast<uint8_t>(bottom >> 8)};
      return send_data_pdu(kPdu2SuppressOutput, ConstByteView(body, sizeof body));
    }
    case InputEvent::Kind::Resize:   // (display control sends it once the size settles)
      if (channels_) (void)channels_->request_resize(static_cast<uint32_t>(event.value), static_cast<uint32_t>(event.value2));
      return true;
  }
  return true;
}

}  // namespace network::remote::rdp
