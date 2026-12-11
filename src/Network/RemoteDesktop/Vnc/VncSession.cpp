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

#include "Network/RemoteDesktop/Vnc/VncSession.hpp"
#include "Audio/AudioMixer.hpp"
#include "Audio/AudioStream.hpp"
#include "Crypto/Crypto.hpp"
#include "Hardware/VideoCodec/Software/Jpeg.hpp"
#include "Network/RemoteDesktop/RemoteKeys.hpp"
#include "Network/Tls/TlsSocket.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote {

using namespace vnc;

namespace {

constexpr uint32_t kMaxReason = 65536;                 // a failure reason or desktop name longer than this is cut
constexpr uint32_t kMaxName = 1u << 20;
constexpr uint32_t kMaxCutText = 16u << 20;
// The Extended Clipboard: the most a message may carry (compressed), and the most its data may inflate to (the text this end takes, kMaxCutText,
// and the sizes and NULs around it).
constexpr uint32_t kMaxExtendedCutText = kMaxCutText + (1u << 20);
constexpr uint64_t kMaxClipboardInflated = uint64_t{kMaxCutText} + 4096;
constexpr uint32_t kMaxCursorSide = 1024;
constexpr uint32_t kMaxAuthTries = 3;
constexpr uint32_t kWheelClicksLimit = 64;

// Client message types (RFC 6143 7.5) and QEMU's.
constexpr uint8_t kSetPixelFormat = 0, kSetEncodings = 2, kUpdateRequest = 3, kKeyEvent = 4, kPointerEvent = 5, kClientCutText = 6,
                  kEnableContinuousUpdates = 150, kClientFence = 248, kSetDesktopSize = 251, kQemuClientMessage = 255;
// Server message types.
constexpr uint8_t kFramebufferUpdate = 0, kSetColourMapEntries = 1, kBell = 2, kServerCutText = 3, kEndOfContinuousUpdates = 150, kServerFence = 248,
                  kQemuServerMessage = 255;
constexpr uint8_t kQemuAudioMessage = 1;   // (the submessage type of QEMU's audio, client and server)
// QEMU audio: the most one data message may carry (QEMU sends what its capture produced since the last one: a few kilobytes), and the ring
// the stream plays from (about two seconds at 48 kHz stereo).
constexpr uint32_t kMaxAudioData = 1u << 20;
constexpr uint32_t kAudioRingBytes = 384 * 1024;
// The payload of this end's fences: a mark, then the fence's number.
constexpr uint8_t kFenceMark[4] = {'T', 'C', 'O', 'S'};

// The pointer buttons as RFB's button mask has them (bits 0..6: left, middle, right, wheel up, down, left, right).
uint8_t vnc_buttons(uint8_t buttons) {
  return static_cast<uint8_t>(((buttons & button::kLeft) ? 1 : 0) | ((buttons & button::kMiddle) ? 2 : 0) | ((buttons & button::kRight) ? 4 : 0));
}
// The back and forward buttons as the ExtendedMouseButtons pseudo-encoding's extended-buttons-mask has them (bit 0 back, bit 1 forward).
uint8_t vnc_extended_buttons(uint8_t buttons) {
  return static_cast<uint8_t>(((buttons & button::kBack) ? 1 : 0) | ((buttons & button::kForward) ? 2 : 0));
}

// The TLS of the anonymous types (VeNCrypt TLSNone, TLSVnc, TLSPlain and the old "TLS" type): anonymous Diffie-Hellman, no certificate.
void configure_anonymous(TlsConfig& config, void*) {
  config.anonymous = true;
}
bool vencrypt_anonymous(uint32_t subtype) { return subtype == kVencryptTlsNone || subtype == kVencryptTlsVnc || subtype == kVencryptTlsPlain; }

const char* vencrypt_name(uint32_t subtype) {
  switch (subtype) {
    case kVencryptPlain: return "VeNCrypt Plain";
    case kVencryptTlsNone: return "VeNCrypt TLSNone";
    case kVencryptTlsVnc: return "VeNCrypt TLSVnc";
    case kVencryptTlsPlain: return "VeNCrypt TLSPlain";
    case kVencryptX509None: return "VeNCrypt X509None";
    case kVencryptX509Vnc: return "VeNCrypt X509Vnc";
    case kVencryptX509Plain: return "VeNCrypt X509Plain";
    default: return "VeNCrypt";
  }
}

// The default encodings, best first, then the pseudo-encodings.
constexpr int32_t kDefaultEncodings[] = {kTight, kZrle, kHextile, kZlib, kRre, kCopyRect, kRaw, kCursor, kDesktopSize, kExtendedDesktopSize, kLastRect,
                                         kQemuExtendedKey, kQemuLedState, kExtendedMouseButtons, kExtendedClipboard, kFence, kContinuousUpdates, kQemuAudio,
                                         kCompressLevel0 + 6, kQualityLevel0 + 8};

}  // namespace

void vnc::vnc_auth_response(StringView password, const uint8_t challenge[16], uint8_t response[16]) {
  uint8_t key[8] = {};
  for (uint64_t i = 0; i < 8 && i < password.size(); ++i) {
    // The DES key is the password with each byte's bits in reverse order (the historical quirk of VNC's d3des).
    uint8_t c = static_cast<uint8_t>(password[i]), r = 0;
    for (int b = 0; b < 8; ++b) r = static_cast<uint8_t>(r | (((c >> b) & 1) << (7 - b)));
    key[i] = r;
  }
  crypto::Des des;
  des.set_key(key);
  des.encrypt_block(challenge, response);
  des.encrypt_block(challenge + 8, response + 8);
  for (uint8_t& k : key) k = 0;
}

VncSession::VncSession(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host)
    : RemoteSession(allocator, Protocol::Vnc, environment, host),
      zlib_stream_(allocator),
      zrle_stream_(allocator),
      tight_streams_{vnc::ZlibStream(allocator), vnc::ZlibStream(allocator), vnc::ZlibStream(allocator), vnc::ZlibStream(allocator)},
      scratch_(allocator),
      pixels_(allocator),
      screens_(allocator),
      local_clipboard_(allocator) {}

VncSession::~VncSession() {
  disconnect();
  wait();   // (the thread uses this object's members: it must be gone before they are)
  if (audio_stream_) audio_stream_->close();   // (what is queued still plays)
}

void VncSession::set_encodings(ArrayView<const int32_t> encodings) {
  encoding_count_ = 0;
  for (const int32_t e : encodings)
    if (encoding_count_ < kMaxEncodings) encodings_[encoding_count_++] = e;
}

VncSession::Statistics VncSession::statistics() const {
  kernel::ScopedMutex lock(stats_mutex_);
  return stats_;
}

void VncSession::seen(int32_t encoding) {
  kernel::ScopedMutex lock(stats_mutex_);
  ++stats_.rectangles;
  for (uint32_t i = 0; i < sizeof kEncodingBits / sizeof kEncodingBits[0]; ++i)
    if (kEncodingBits[i] == encoding) stats_.encodings_seen |= 1u << i;
}

// --- the connection and signing in ----------------------------------------------------------------------------------------------------

void VncSession::protocol_main() {
  for (;;) {
    if (!open_connection()) return;
    const Outcome outcome = handshake();
    if (outcome == Outcome::Ok) break;
    if (outcome == Outcome::Fail) return;
    // A new connection: RFB servers close it after a refused password, and VeNCrypt cannot go back to the list of types.
    if (auth_failed_) {
      if (++auth_tries_ >= kMaxAuthTries) return;   // (the AuthenticationFailed stays)
      if (!clear_failure()) return;
      if (!ask_credentials(fields_, true)) return;
    } else if (!clear_failure()) {
      return;
    }
  }
  if (!initialise()) return;
  (void)run_messages();
}

VncSession::Outcome VncSession::handshake() {
  auth_failed_ = false;
  // ProtocolVersion: "RFB xxx.yyy\n".
  uint8_t version[12];
  if (!read(ByteView(version, 12))) return Outcome::Fail;
  uint32_t major = 0, minor = 0;
  bool ok = version[0] == 'R' && version[1] == 'F' && version[2] == 'B' && version[3] == ' ' && version[7] == '.' && version[11] == '\n';
  for (int i = 4; i < 7 && ok; ++i) ok = version[i] >= '0' && version[i] <= '9', major = major * 10 + (version[i] - '0');
  for (int i = 8; i < 11 && ok; ++i) ok = version[i] >= '0' && version[i] <= '9', minor = minor * 10 + (version[i] - '0');
  if (!ok) [[unlikely]] {
    fail(SessionError::Protocol, "the computer is not a VNC server");
    return Outcome::Fail;
  }
  if (major < 3) [[unlikely]] {
    fail(SessionError::Unsupported, "the VNC server's protocol version is too old");
    return Outcome::Fail;
  }
  // 3.3 (and 3.5, which some old servers say), 3.7, and 3.8 for anything newer (3.889 from Apple, 4.x, 5.x).
  const uint32_t agreed = major > 3 ? 8 : minor >= 8 ? 8 : minor == 7 ? 7 : 3;
  __atomic_store_n(&minor_, agreed, __ATOMIC_RELEASE);
  const uint8_t reply[12] = {'R', 'F', 'B', ' ', '0', '0', '3', '.', '0', '0', static_cast<uint8_t>('0' + agreed), '\n'};
  if (!write(ConstByteView(reply, 12))) return Outcome::Fail;
  set_state(SessionState::Authenticating);
  const Outcome outcome = agreed == 3 ? security_3_3() : security_list();
  if (outcome != Outcome::Ok) return outcome;

  // What the status bar says about the connection.
  String text(allocator());
  const uint32_t type = security_type();
  const char* name = type == kSecurityTls ? (inner_security_type() == kSecurityVnc ? "VNC authentication" : "no authentication") : vencrypt_name(type);
  bool built = true;
  if (tls() && tls()->anonymous()) {
    // Encrypted, but with nobody vouching for the other end: an active attacker in between would not be noticed.
    built = text.assign("Anonymous TLS 1.2 (identity not verified), ") && text.append(name);
  } else if (tls()) {
    built = text.assign(tls()->protocol_version() == 0x0304 ? "TLS 1.3, " : "TLS 1.2, ") && text.append(name);
  } else {
    built = text.assign(type == kSecurityNone ? "No authentication" : type == kSecurityVnc ? "VNC authentication" : vencrypt_name(type)) &&
            text.append(", not encrypted");
  }
  if (built) set_security(text.view());
  return Outcome::Ok;
}

bool VncSession::read_reason(String* out) {
  uint32_t length = 0;
  if (!read_be32(&length)) return false;
  const uint32_t kept = length < kMaxReason ? length : kMaxReason;
  scratch_.clear();
  if (!read_append(&scratch_, kept) || !skip(length - kept)) return false;
  if (is_valid_utf8(scratch_.view())) return out->assign(StringView(reinterpret_cast<const char*>(scratch_.view().data()), scratch_.size())) || fail(SessionError::OutOfMemory);
  ByteBuffer utf8(allocator());
  if (!latin1_to_utf8(scratch_.view(), &utf8) || !out->assign(StringView(reinterpret_cast<const char*>(utf8.view().data()), utf8.size()))) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  return true;
}

VncSession::Outcome VncSession::security_3_3() {
  uint32_t type = 0;
  if (!read_be32(&type)) return Outcome::Fail;
  __atomic_store_n(&security_, type, __ATOMIC_RELEASE);
  if (type == 0) {   // the connection failed, and why
    String reason(allocator());
    if (!read_reason(&reason)) return Outcome::Fail;
    fail(SessionError::ServerDenied, reason.view());
    return Outcome::Fail;
  }
  if (type == kSecurityNone) return Outcome::Ok;   // (3.3: no SecurityResult after None)
  if (type == kSecurityVnc) {
    const Outcome o = vnc_authentication();
    return o == Outcome::Ok ? security_result(false) : o;
  }
  fail(SessionError::Unsupported, "the VNC server asks for a kind of security this viewer does not have");
  return Outcome::Fail;
}

VncSession::Outcome VncSession::security_list() {
  uint8_t count = 0;
  if (!read_u8(&count)) return Outcome::Fail;
  if (count == 0) {
    String reason(allocator());
    if (!read_reason(&reason)) return Outcome::Fail;
    fail(SessionError::ServerDenied, reason.view());
    return Outcome::Fail;
  }
  uint8_t types[255];
  if (!read(ByteView(types, count))) return Outcome::Fail;
  bool none = false, vnc = false, vencrypt_offered = false, tls_offered = false;
  for (uint32_t i = 0; i < count; ++i) {
    none |= types[i] == kSecurityNone;
    vnc |= types[i] == kSecurityVnc;
    tls_offered |= types[i] == kSecurityTls;
    vencrypt_offered |= types[i] == kSecurityVencrypt;
  }
  offered_ = static_cast<uint8_t>((none ? 1 : 0) | (vnc ? 2 : 0) | (tls_offered ? 4 : 0));
  // VeNCrypt first (its TLS protects the session, with a certificate where the server has one), then the old anonymous TLS type, then no
  // authentication, then VNC authentication.
  const uint8_t choice = vencrypt_offered && !avoid_vencrypt_ ? kSecurityVencrypt : tls_offered ? kSecurityTls : none ? kSecurityNone : vnc ? kSecurityVnc : 0;
  if (choice == 0) {
    fail(SessionError::Unsupported, avoid_vencrypt_ ? "the VNC server's VeNCrypt offers only Plain, which would send the password unencrypted"
                                                    : "the VNC server asks for a kind of security this viewer does not have");
    return Outcome::Fail;
  }
  if (!write(ConstByteView(&choice, 1))) return Outcome::Fail;
  __atomic_store_n(&security_, uint32_t{choice}, __ATOMIC_RELEASE);
  if (choice == kSecurityNone) return security_result(true);
  if (choice == kSecurityVnc) {
    const Outcome o = vnc_authentication();
    return o == Outcome::Ok ? security_result(false) : o;
  }
  if (choice == kSecurityTls) return anonymous_tls();
  return vencrypt();
}

// The old "TLS" type (18) of Vino and gtk-vnc: anonymous TLS at once, then inside it the list of types again (a count and the types, as 3.7
// and 3.8 send it), of which None and VNC authentication are taken.
VncSession::Outcome VncSession::anonymous_tls() {
  if (!start_tls("vnc", configure_anonymous)) return Outcome::Fail;
  set_state(SessionState::Authenticating);
  uint8_t count = 0;
  if (!read_u8(&count)) return Outcome::Fail;
  if (count == 0) {
    String reason(allocator());
    if (!read_reason(&reason)) return Outcome::Fail;
    fail(SessionError::ServerDenied, reason.view());
    return Outcome::Fail;
  }
  uint8_t types[255];
  if (!read(ByteView(types, count))) return Outcome::Fail;
  bool none = false, vnc = false;
  for (uint32_t i = 0; i < count; ++i) {
    none |= types[i] == kSecurityNone;
    vnc |= types[i] == kSecurityVnc;
  }
  const uint8_t choice = none ? kSecurityNone : vnc ? kSecurityVnc : 0;
  if (choice == 0) [[unlikely]] {
    fail(SessionError::Unsupported, "the VNC server asks for a kind of security inside TLS that this viewer does not have");
    return Outcome::Fail;
  }
  if (!write(ConstByteView(&choice, 1))) return Outcome::Fail;
  __atomic_store_n(&inner_security_, uint32_t{choice}, __ATOMIC_RELEASE);
  if (choice == kSecurityNone) return security_result(true);
  const Outcome o = vnc_authentication();
  return o == Outcome::Ok ? security_result(false) : o;
}

VncSession::Outcome VncSession::vnc_authentication() {
  uint8_t challenge[16];
  if (!read(ByteView(challenge, 16))) return Outcome::Fail;
  fields_ = CredentialFields::Password;
  if (credentials().password.empty() && !ask_credentials(CredentialFields::Password, false)) return Outcome::Fail;
  uint8_t response[16];
  vnc_auth_response(credentials().password.view(), challenge, response);
  const bool sent = write(ConstByteView(response, 16));
  for (uint8_t& b : response) b = 0;
  return sent ? Outcome::Ok : Outcome::Fail;
}

VncSession::Outcome VncSession::plain_authentication() {
  fields_ = CredentialFields::UserAndPassword;
  if ((credentials().user.empty() || credentials().password.empty()) && !ask_credentials(CredentialFields::UserAndPassword, false)) return Outcome::Fail;
  const StringView user = credentials().user.view(), password = credentials().password.view();
  if (user.size() > 0xFFFFFFFFu || password.size() > 0xFFFFFFFFu) [[unlikely]] {
    fail(SessionError::AuthenticationFailed);
    return Outcome::Fail;
  }
  uint8_t lengths[8];
  ByteWriter w{ByteView(lengths, 8)};
  w.be32(static_cast<uint32_t>(user.size()));
  w.be32(static_cast<uint32_t>(password.size()));
  if (!write(w.written()) || !write(ConstByteView(reinterpret_cast<const uint8_t*>(user.data()), user.size())) ||
      !write(ConstByteView(reinterpret_cast<const uint8_t*>(password.data()), password.size())))
    return Outcome::Fail;
  return Outcome::Ok;
}

VncSession::Outcome VncSession::vencrypt() {
  uint8_t version[2];
  if (!read(ByteView(version, 2))) return Outcome::Fail;
  if (version[0] != 0 || version[1] < 2) [[unlikely]] {
    fail(SessionError::Unsupported, "the VNC server's VeNCrypt version is not 0.2");
    return Outcome::Fail;
  }
  const uint8_t ours[2] = {0, 2};
  if (!write(ConstByteView(ours, 2))) return Outcome::Fail;
  uint8_t status = 0, count = 0;
  if (!read_u8(&status)) return Outcome::Fail;
  if (status != 0) [[unlikely]] {
    fail(SessionError::Unsupported, "the VNC server refused VeNCrypt 0.2");
    return Outcome::Fail;
  }
  if (!read_u8(&count)) return Outcome::Fail;
  bool have[7] = {};   // Plain, TLSNone, TLSVnc, TLSPlain, X509None, X509Vnc, X509Plain
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t subtype = 0;
    if (!read_be32(&subtype)) return Outcome::Fail;
    if (subtype >= kVencryptPlain && subtype <= kVencryptX509Plain) have[subtype - kVencryptPlain] = true;
  }
  // X.509 first (the identity can be checked), then anonymous TLS (encrypted, but nobody vouches for the server), then Plain, which sends the
  // password in the clear: taken only when the server's own list has nothing else (VNC authentication at least does not show the password
  // to an eavesdropper).
  uint32_t choice = have[4] ? kVencryptX509None : have[5] ? kVencryptX509Vnc : have[6] ? kVencryptX509Plain : 0;
  if (choice == 0) choice = have[1] ? kVencryptTlsNone : have[2] ? kVencryptTlsVnc : have[3] ? kVencryptTlsPlain : 0;
  if (choice == 0 && have[0] && offered_ == 0) choice = kVencryptPlain;
  if (choice == 0) {
    if (offered_ != 0 && have[0]) {   // the server's list had other types too: a new connection takes one of those
      avoid_vencrypt_ = true;
      fail(SessionError::Unsupported, "the VNC server's VeNCrypt offers only Plain");
      return Outcome::Retry;
    }
    fail(SessionError::Unsupported, "the VNC server's VeNCrypt offers no kind of security this viewer has");
    return Outcome::Fail;
  }
  uint8_t chosen[4] = {static_cast<uint8_t>(choice >> 24), static_cast<uint8_t>(choice >> 16), static_cast<uint8_t>(choice >> 8), static_cast<uint8_t>(choice)};
  if (!write(ConstByteView(chosen, 4))) return Outcome::Fail;
  __atomic_store_n(&security_, choice, __ATOMIC_RELEASE);
  if (choice != kVencryptPlain) {
    uint8_t accepted = 0;
    if (!read_u8(&accepted)) return Outcome::Fail;
    if (accepted == 0) [[unlikely]] {
      fail(SessionError::Tls, "the VNC server could not start TLS");
      return Outcome::Fail;
    }
    if (!start_tls("vnc", vencrypt_anonymous(choice) ? configure_anonymous : nullptr)) return Outcome::Fail;
    set_state(SessionState::Authenticating);
  }
  Outcome o = Outcome::Ok;
  if (choice == kVencryptX509Vnc || choice == kVencryptTlsVnc) o = vnc_authentication();
  else if (choice == kVencryptX509Plain || choice == kVencryptTlsPlain || choice == kVencryptPlain) o = plain_authentication();
  return o == Outcome::Ok ? security_result(false) : o;
}

VncSession::Outcome VncSession::security_result(bool after_none) {
  if (after_none && minor_version() < 8) return Outcome::Ok;   // (3.7 sends no SecurityResult for None)
  uint32_t result = 0;
  if (!read_be32(&result)) return Outcome::Fail;
  if (result == 0) return Outcome::Ok;
  String reason(allocator());
  if (minor_version() >= 8 && !read_reason(&reason)) return Outcome::Fail;
  const uint32_t type = security_type();
  const bool password = type == kSecurityVnc || type == kVencryptX509Vnc || type == kVencryptX509Plain || type == kVencryptPlain || type == kVencryptTlsVnc ||
                        type == kVencryptTlsPlain || (type == kSecurityTls && inner_security_type() == kSecurityVnc);
  if (result == 1 && password) {
    auth_failed_ = true;
    fail(SessionError::AuthenticationFailed, reason.view());
    return Outcome::Retry;
  }
  // 2: "too many attempts" (TightVNC), or a refusal of a session that had no password.
  fail(SessionError::ServerDenied, reason.empty() ? (result == 2 ? StringView("too many attempts") : StringView()) : reason.view());
  return Outcome::Fail;
}

bool VncSession::initialise() {
  set_state(SessionState::Starting);
  const uint8_t shared = settings().shared ? 1 : 0;
  if (!write(ConstByteView(&shared, 1))) return false;
  uint8_t init[24];
  if (!read(ByteView(init, 24))) return false;
  ByteReader r{ConstByteView(init, 24)};
  const uint16_t width = r.be16(), height = r.be16();
  (void)r.skip(16);   // (the server's own pixel format: ours is set below)
  const uint32_t name_length = r.be32();
  if (name_length > kMaxName) [[unlikely]] return fail(SessionError::Protocol, "the desktop's name is too long");
  scratch_.clear();
  if (!read_append(&scratch_, name_length)) return false;
  ByteBuffer name(allocator());
  if (is_valid_utf8(scratch_.view()) ? !name.append(scratch_.view()) : !latin1_to_utf8(scratch_.view(), &name)) [[unlikely]] return fail(SessionError::OutOfMemory);
  set_title(StringView(reinterpret_cast<const char*>(name.view().data()), name.size()));
  {
    kernel::ScopedMutex lock(framebuffer().mutex());
    if (!framebuffer().resize(width, height)) [[unlikely]] return fail(SessionError::OutOfMemory);
  }
  format_ = settings().color_depth == 8 ? PixelFormat::bgr233() : settings().color_depth == 16 ? PixelFormat::rgb565() : PixelFormat::rgb888();
  if (!send_setup()) return false;
  set_state(SessionState::Connected);
  return true;
}

bool VncSession::send_setup() {
  uint8_t pf[20] = {kSetPixelFormat, 0, 0, 0};
  format_.write(pf + 4);
  if (!write(ConstByteView(pf, 20))) return false;
  const int32_t* list = encoding_count_ ? encodings_ : kDefaultEncodings;
  uint32_t count = encoding_count_ ? encoding_count_ : static_cast<uint32_t>(sizeof kDefaultEncodings / sizeof kDefaultEncodings[0]);
  uint8_t message[4 + 4 * kMaxEncodings];
  ByteWriter w{ByteView(message, sizeof message)};
  w.u8(kSetEncodings);
  w.u8(0);
  w.be16(0);   // (the count, below)
  uint32_t sent = 0;
  asked_extended_buttons_ = asked_extended_clipboard_ = asked_fence_ = asked_continuous_ = asked_audio_ = false;
  for (uint32_t i = 0; i < count; ++i) {
    // JPEG (the quality level) only where the pixels are 24-bit true colour; the extended clipboard only when the clipboard is shared.
    if (list[i] >= kQualityLevel0 && list[i] <= kQualityLevel0 + 9 && !format_.tight_rgb()) continue;
    if (list[i] == kExtendedClipboard && !settings().clipboard) continue;
    // QEMU audio only where it can be played and the settings want it (RDP's "Play Remote Sound" too).
    if (list[i] == kQemuAudio && !(settings().sound && environment().mixer)) continue;
    asked_extended_buttons_ |= list[i] == kExtendedMouseButtons;
    asked_fence_ |= list[i] == kFence;
    asked_continuous_ |= list[i] == kContinuousUpdates;
    asked_audio_ |= list[i] == kQemuAudio;
    asked_extended_clipboard_ |= list[i] == kExtendedClipboard;
    w.be32(static_cast<uint32_t>(list[i]));
    ++sent;
  }
  w.patch_be16(2, static_cast<uint16_t>(sent));
  if (!write(w.written())) return false;
  return request_update(false);
}

bool VncSession::request_update(bool incremental) {
  uint32_t width, height;
  {
    kernel::ScopedMutex lock(framebuffer().mutex());
    width = framebuffer().width();
    height = framebuffer().height();
  }
  uint8_t m[10];
  ByteWriter w{ByteView(m, 10)};
  w.u8(kUpdateRequest);
  w.u8(incremental ? 1 : 0);
  w.be16(0);
  w.be16(0);
  w.be16(static_cast<uint16_t>(width));
  w.be16(static_cast<uint16_t>(height));
  return write(w.written());
}

// --- the server's messages -----------------------------------------------------------------------------------------------------------

bool VncSession::run_messages() {
  for (;;) {
    uint8_t type = 0;
    if (!read_u8(&type, true)) return false;
    bool ok;
    switch (type) {
      case kFramebufferUpdate: ok = framebuffer_update(); break;
      case kSetColourMapEntries: ok = colour_map(); break;
      case kBell: ring_bell(); ok = true; break;
      case kServerCutText: ok = cut_text(); break;
      // (each only after it was asked for: a server must not send them otherwise)
      case kEndOfContinuousUpdates:
        if (!asked_continuous_) [[unlikely]] return fail(SessionError::Protocol, "the VNC server sent a message of an unknown type");
        ok = end_of_continuous_updates();
        break;
      case kServerFence:
        if (!asked_fence_) [[unlikely]] return fail(SessionError::Protocol, "the VNC server sent a message of an unknown type");
        ok = server_fence();
        break;
      case kQemuServerMessage:
        if (!asked_audio_) [[unlikely]] return fail(SessionError::Protocol, "the VNC server sent a message of an unknown type");
        ok = qemu_server_message();
        break;
      default: return fail(SessionError::Protocol, "the VNC server sent a message of an unknown type");
    }
    if (!ok) return false;
  }
}

bool VncSession::framebuffer_update() {
  uint8_t head[3];
  if (!read(ByteView(head, 3))) return false;
  const uint32_t count = (uint32_t{head[1]} << 8) | head[2];
  bool last_rect_known = false;
  const int32_t* list = encoding_count_ ? encodings_ : kDefaultEncodings;
  const uint32_t listed = encoding_count_ ? encoding_count_ : static_cast<uint32_t>(sizeof kDefaultEncodings / sizeof kDefaultEncodings[0]);
  for (uint32_t i = 0; i < listed; ++i) last_rect_known |= list[i] == kLastRect;
  const bool open_ended = count == 0xFFFF && last_rect_known;   // (with LastRect the count may be "until LastRect")
  for (uint32_t i = 0; open_ended || i < count; ++i) {
    uint8_t rect[12];
    if (!read(ByteView(rect, 12))) return false;
    ByteReader r{ConstByteView(rect, 12)};
    const uint32_t x = r.be16(), y = r.be16(), w = r.be16(), h = r.be16();
    const int32_t encoding = static_cast<int32_t>(r.be32());
    bool last = false;
    if (!rectangle(encoding, x, y, w, h, &last)) return false;
    notify();
    if (last) break;
  }
  {
    kernel::ScopedMutex lock(stats_mutex_);
    ++stats_.updates;
  }
  notify();
  // The size the settings ask for, once the server has said it can change its desktop's (0 x 0: keep the server's).
  if (!size_asked_ && protocol_can_resize() && settings().width && settings().height && !settings().view_only) {
    size_asked_ = true;
    const uint32_t w = settings().width > 0xFFFF ? 0xFFFF : settings().width, h = settings().height > 0xFFFF ? 0xFFFF : settings().height;
    uint32_t fw, fh;
    {
      kernel::ScopedMutex lock(framebuffer().mutex());
      fw = framebuffer().width();
      fh = framebuffer().height();
    }
    if ((w != fw || h != fh) && !send_desktop_size(w, h)) return false;
  }
  const bool full = full_update_;
  full_update_ = false;
  if (!visible_) {
    update_wanted_ = true;
    return true;
  }
  // Continuous updates, once the server has said it has them (as TigerVNC's viewer: after the first update), for the whole framebuffer; enabled
  // again for a new size. While they are on, only a full update (after a resize) is asked for.
  if (continuous_updates_supported() && !continuous_on_ && !continuous_refused_) {
    if (!enable_continuous(true)) return false;
    return (!full || request_update(false)) && send_latency_fence();
  }
  if (continuous_on_) {
    uint32_t fw, fh;
    {
      kernel::ScopedMutex lock(framebuffer().mutex());
      fw = framebuffer().width();
      fh = framebuffer().height();
    }
    if ((fw != region_width_ || fh != region_height_) && !enable_continuous(true)) return false;
    return (!full || request_update(false)) && send_latency_fence();
  }
  return request_update(!full);
}

// EnableContinuousUpdates for the whole framebuffer (enable), or off: the server then answers with EndOfContinuousUpdates, which is expected.
bool VncSession::enable_continuous(bool enable) {
  uint32_t width, height;
  {
    kernel::ScopedMutex lock(framebuffer().mutex());
    width = framebuffer().width();
    height = framebuffer().height();
  }
  width = width > 0xFFFF ? 0xFFFF : width;
  height = height > 0xFFFF ? 0xFFFF : height;
  uint8_t m[10];
  ByteWriter w{ByteView(m, 10)};
  w.u8(kEnableContinuousUpdates);
  w.u8(enable ? 1 : 0);
  w.be16(0);
  w.be16(0);
  w.be16(static_cast<uint16_t>(width));
  w.be16(static_cast<uint16_t>(height));
  if (enable) {
    region_width_ = static_cast<uint16_t>(width);
    region_height_ = static_cast<uint16_t>(height);
  } else {
    ++pending_ends_;
  }
  __atomic_store_n(&continuous_on_, enable, __ATOMIC_RELEASE);
  return write(w.written());
}

// EndOfContinuousUpdates: the first says the server has them; one for each disable of this end is expected; any other means the server ended
// them itself, and updates are asked for again.
bool VncSession::end_of_continuous_updates() {
  __atomic_store_n(&continuous_supported_, true, __ATOMIC_RELEASE);
  if (pending_ends_ > 0) {
    --pending_ends_;
    return true;
  }
  if (!continuous_on_) return true;
  __atomic_store_n(&continuous_on_, false, __ATOMIC_RELEASE);
  continuous_refused_ = true;
  if (!visible_) {
    update_wanted_ = true;
    return true;
  }
  return request_update(true);
}

// A ServerFence: the padding, the flags, the payload's length and the payload (at most 64 bytes).
bool VncSession::server_fence() {
  uint8_t head[8];
  if (!read(ByteView(head, 8))) return false;
  ByteReader r{ConstByteView(head, 8)};
  (void)r.skip(3);
  const uint32_t flags = r.be32();
  const uint32_t length = r.u8();
  if (length > fence::kMaxPayload) [[unlikely]] return fail(SessionError::Protocol, "the VNC server's fence carries more than 64 bytes");
  uint8_t payload[fence::kMaxPayload];
  if (!read(ByteView(payload, length))) return false;
  __atomic_store_n(&fence_supported_, true, __ATOMIC_RELEASE);
  if (flags & fence::kRequest) {
    // The answer: the same payload, the flags this end honours (unknown ones cleared). Everything before the fence has been decoded into the
    // framebuffer (BlockBefore), and nothing after it is read before this is sent (BlockAfter; SyncNext's message is the next one read).
    {
      kernel::ScopedMutex lock(stats_mutex_);
      ++stats_.fences_answered;
    }
    return send_fence(flags & fence::kKnown, ConstByteView(payload, length));
  }
  // An answer: to this end's fence in flight, or to nothing this end knows (ignored).
  if (!fence_out_ || length != 8 || !ConstByteView(payload, 4).equals(ConstByteView(kFenceMark, 4))) return true;
  ByteReader p{ConstByteView(payload + 4, 4)};
  if (p.be32() != fence_sequence_) return true;
  fence_out_ = false;
  input_confirmed_ = fence_input_mark_;   // (BlockBefore: the server took all the input sent before the fence)
  {
    kernel::ScopedMutex lock(stats_mutex_);
    ++stats_.fence_round_trips;
    const uint64_t took = now_ms() - fence_sent_ms_;
    stats_.round_trip_ms = took > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<uint32_t>(took);
  }
  if (pointer_held_ && !flush_held_pointer()) return false;
  // Input went out since that fence: another one, so that it too is confirmed.
  return input_bytes_ == input_confirmed_ || send_latency_fence();
}

bool VncSession::send_fence(uint32_t flags, ConstByteView payload) {
  uint8_t m[9 + fence::kMaxPayload];
  ByteWriter w{ByteView(m, sizeof m)};
  w.u8(kClientFence);
  w.u8(0);
  w.be16(0);
  w.be32(flags);
  w.u8(static_cast<uint8_t>(payload.size()));
  w.bytes(payload);
  return write(w.written());
}

// This end's fence (Request|BlockBefore), when the server has fences and none of ours is in flight.
bool VncSession::send_latency_fence() {
  if (!fence_supported() || fence_out_) return true;
  uint8_t payload[8];
  ByteWriter w{ByteView(payload, 8)};
  w.bytes(ConstByteView(kFenceMark, 4));
  w.be32(++fence_sequence_);
  fence_out_ = true;
  fence_sent_ms_ = now_ms();
  fence_input_mark_ = input_bytes_;
  return send_fence(fence::kRequest | fence::kBlockBefore, w.written());
}

// QEMU's server message: its audio (submessage 1), the only one there is: the end of a stream, its beginning, and data in the format set.
bool VncSession::qemu_server_message() {
  uint8_t head[3];
  if (!read(ByteView(head, 3))) return false;
  if (head[0] != kQemuAudioMessage) [[unlikely]] return fail(SessionError::Protocol, "the VNC server sent a QEMU message of an unknown kind");
  const uint16_t operation = static_cast<uint16_t>((uint32_t{head[1]} << 8) | head[2]);
  switch (operation) {
    case qemu_audio::kEnd:   // the stream ended: what is queued plays out
      if (audio_stream_) audio_stream_->close();
      audio_stream_ = SharedPointer<audio::AudioStream>();
      return true;
    case qemu_audio::kBegin: {
      {
        kernel::ScopedMutex lock(stats_mutex_);
        ++stats_.audio_streams;
      }
      open_audio_stream();
      return true;
    }
    case qemu_audio::kData: {
      uint32_t length = 0;
      if (!read_be32(&length)) return false;
      // (the format set is 16-bit stereo: whole frames of four bytes)
      if (length > kMaxAudioData || length % 4 != 0) [[unlikely]] return fail(SessionError::Protocol, "the VNC server's audio data is not valid");
      scratch_.clear();
      if (!read_append(&scratch_, length)) return false;
      open_audio_stream();
      // (a ring that is full - a server far ahead of what is heard - drops the rest, as RDP's sound does; a mixer that had no room for another
      // stream plays nothing)
      const uint32_t taken = audio_stream_ ? audio_stream_->write(scratch_.view()) : 0;
      kernel::ScopedMutex lock(stats_mutex_);
      stats_.audio_bytes += taken;
      return true;
    }
    default: return fail(SessionError::Protocol, "the VNC server sent an unknown audio operation");
  }
}

// A stream of the mixer in the format asked of the server, if there is none.
void VncSession::open_audio_stream() {
  if (audio_stream_ || !environment().mixer) return;
  audio::StreamFormat format;
  format.sample_rate = hardware::kAudioSampleRate;
  format.channels = 2;
  format.type = audio::SampleType::S16;
  audio_stream_ = environment().mixer->open_stream(format, kAudioRingBytes);
  if (audio_stream_) audio_stream_->set_label("Remote Desktop");
}

// The server answered QEMU audio: the format this end plays (signed 16-bit little-endian stereo at the mixer's rate), then capture on.
bool VncSession::enable_audio() {
  if (audio_enabled()) return true;
  uint8_t m[14];
  ByteWriter w{ByteView(m, 14)};
  w.u8(kQemuClientMessage);
  w.u8(kQemuAudioMessage);
  w.be16(qemu_audio::kSetFormat);
  w.u8(qemu_audio::kS16);
  w.u8(2);
  w.be32(hardware::kAudioSampleRate);
  w.u8(kQemuClientMessage);
  w.u8(kQemuAudioMessage);
  w.be16(qemu_audio::kEnable);
  __atomic_store_n(&audio_enabled_, true, __ATOMIC_RELEASE);
  return write(w.written());
}

bool VncSession::rectangle(int32_t encoding, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool* last) {
  seen(encoding);
  switch (encoding) {
    case kRaw: case kCopyRect: case kRre: case kHextile: case kZlib: case kZrle: case kTight: {
      uint32_t fw, fh;
      {
        kernel::ScopedMutex lock(framebuffer().mutex());
        fw = framebuffer().width();
        fh = framebuffer().height();
      }
      if (x > fw || w > fw - x || y > fh || h > fh - y) [[unlikely]] return fail(SessionError::Protocol, "the VNC server drew outside its screen");
      if (w == 0 || h == 0) return true;
      break;
    }
    default: break;
  }
  switch (encoding) {
    case kRaw: return raw(x, y, w, h);
    case kCopyRect: return copy_rect(x, y, w, h);
    case kRre: return rre(x, y, w, h);
    case kHextile: return hextile(x, y, w, h);
    case kZlib: return zlib(x, y, w, h);
    case kZrle: return zrle(x, y, w, h);
    case kTight: return tight(x, y, w, h);
    case kCursor: return cursor(x, y, w, h);
    case kDesktopSize:
      full_update_ = true;
      return resize_framebuffer(w, h);
    case kExtendedDesktopSize: return extended_desktop_size(x, y, w, h);
    case kLastRect: *last = true; return true;
    case kQemuExtendedKey: qemu_keys_ = true; return true;
    case kQemuAudio:   // (the server's empty rectangle: it has audio)
      if (!asked_audio_) [[unlikely]] return fail(SessionError::Protocol, "the VNC server used an encoding this viewer did not ask for");
      return enable_audio();
    case kExtendedMouseButtons:   // (the server's empty rectangle: the extended PointerEvent may be sent from now on)
      if (!asked_extended_buttons_) [[unlikely]] return fail(SessionError::Protocol, "the VNC server used an encoding this viewer did not ask for");
      __atomic_store_n(&extended_buttons_, true, __ATOMIC_RELEASE);
      return true;
    case kQemuLedState: {
      uint8_t state = 0;
      if (!read_u8(&state)) return false;
      leds_ = state & 7;
      led_known_ = true;
      return true;
    }
    default: return fail(SessionError::Protocol, "the VNC server used an encoding this viewer did not ask for");
  }
}

bool VncSession::read_pixel(uint32_t* argb) {
  uint8_t p[4];
  const uint32_t n = format_.bytes();
  if (!read(ByteView(p, n))) return false;
  *argb = format_.to_argb(ConstByteView(p, n));
  return true;
}

bool VncSession::put_pixels(uint32_t x, uint32_t y, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels) {
  kernel::ScopedMutex lock(framebuffer().mutex());
  if (!framebuffer().put(static_cast<int32_t>(x), static_cast<int32_t>(y), w, h, pixels, w)) [[unlikely]] return fail(SessionError::Protocol);
  return true;
}

bool VncSession::fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t argb) {
  kernel::ScopedMutex lock(framebuffer().mutex());
  framebuffer().fill(static_cast<int32_t>(x), static_cast<int32_t>(y), w, h, argb);
  return true;
}

bool VncSession::raw(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  const uint32_t bpp = format_.bytes();
  pixels_.clear();
  if (!pixels_.resize(w)) [[unlikely]] return fail(SessionError::OutOfMemory);
  for (uint32_t row = 0; row < h; ++row) {
    scratch_.clear();
    if (!read_append(&scratch_, uint64_t{w} * bpp)) return false;
    const ConstByteView data = scratch_.view();
    for (uint32_t i = 0; i < w; ++i) pixels_[i] = format_.to_argb(data.subview(uint64_t{i} * bpp, bpp));
    if (!put_pixels(x, y + row, w, 1, pixels_.view())) return false;
  }
  return true;
}

bool VncSession::copy_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  uint16_t sx = 0, sy = 0;
  if (!read_be16(&sx) || !read_be16(&sy)) return false;
  kernel::ScopedMutex lock(framebuffer().mutex());
  if (sx > framebuffer().width() || w > framebuffer().width() - sx || sy > framebuffer().height() || h > framebuffer().height() - sy) [[unlikely]]
    return fail(SessionError::Protocol, "the VNC server copied from outside its screen");
  framebuffer().copy(sx, sy, w, h, static_cast<int32_t>(x), static_cast<int32_t>(y));
  return true;
}

bool VncSession::rre(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  uint32_t count = 0, background = 0;
  if (!read_be32(&count) || !read_pixel(&background)) return false;
  if (!fill(x, y, w, h, background)) return false;
  const uint32_t bpp = format_.bytes();
  uint8_t sub[12];
  for (uint32_t i = 0; i < count; ++i) {
    if (!read(ByteView(sub, bpp + 8))) return false;
    const uint32_t colour = format_.to_argb(ConstByteView(sub, bpp));
    ByteReader r{ConstByteView(sub + bpp, 8)};
    const uint32_t sx = r.be16(), sy = r.be16(), sw = r.be16(), sh = r.be16();
    if (sx > w || sw > w - sx || sy > h || sh > h - sy) [[unlikely]] return fail(SessionError::Protocol, "an RRE rectangle lies outside its area");
    if (!fill(x + sx, y + sy, sw, sh, colour)) return false;
  }
  return true;
}

bool VncSession::hextile(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  constexpr uint8_t kRawTile = 1, kBackground = 2, kForeground = 4, kAnySubrects = 8, kColoured = 16;
  const uint32_t bpp = format_.bytes();
  uint32_t background = 0xFF000000u, foreground = 0xFFFFFFFFu;
  uint32_t tile[256];
  for (uint32_t ty = 0; ty < h; ty += 16) {
    const uint32_t th = h - ty < 16 ? h - ty : 16;
    for (uint32_t tx = 0; tx < w; tx += 16) {
      const uint32_t tw = w - tx < 16 ? w - tx : 16;
      uint8_t sub = 0;
      if (!read_u8(&sub)) return false;
      if (sub & kRawTile) {
        scratch_.clear();
        if (!read_append(&scratch_, uint64_t{tw} * th * bpp)) return false;
        for (uint32_t i = 0; i < tw * th; ++i) tile[i] = format_.to_argb(scratch_.view().subview(uint64_t{i} * bpp, bpp));
        if (!put_pixels(x + tx, y + ty, tw, th, ArrayView<const uint32_t>(tile, tw * th))) return false;
        continue;
      }
      if ((sub & kBackground) && !read_pixel(&background)) return false;
      if ((sub & kForeground) && !read_pixel(&foreground)) return false;
      for (uint32_t i = 0; i < tw * th; ++i) tile[i] = background;
      if (sub & kAnySubrects) {
        uint8_t count = 0;
        if (!read_u8(&count)) return false;
        const uint32_t size = ((sub & kColoured) ? bpp : 0) + 2;
        scratch_.clear();
        if (!read_append(&scratch_, uint64_t{count} * size)) return false;
        ByteReader r(scratch_.view());
        for (uint32_t i = 0; i < count; ++i) {
          uint32_t colour = foreground;
          if (sub & kColoured) colour = format_.to_argb(r.take(bpp));
          const uint8_t xy = r.u8(), wh = r.u8();
          const uint32_t sx = xy >> 4, sy = xy & 15u, sw = (wh >> 4) + 1u, sh = (wh & 15u) + 1u;
          if (!r.ok() || sx + sw > tw || sy + sh > th) [[unlikely]] return fail(SessionError::Protocol, "a Hextile subrectangle lies outside its tile");
          for (uint32_t yy = sy; yy < sy + sh; ++yy)
            for (uint32_t xx = sx; xx < sx + sw; ++xx) tile[yy * tw + xx] = colour;
        }
      }
      if (!put_pixels(x + tx, y + ty, tw, th, ArrayView<const uint32_t>(tile, tw * th))) return false;
    }
  }
  return true;
}

bool VncSession::zlib(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  uint32_t length = 0;
  if (!read_be32(&length)) return false;
  const uint32_t bpp = format_.bytes();
  const uint64_t expected = uint64_t{w} * h * bpp;
  if (length > expected + expected / 8 + 1024 * 1024) [[unlikely]] return fail(SessionError::Protocol, "a Zlib rectangle is longer than its picture could be");
  scratch_.clear();
  if (!read_append(&scratch_, length)) return false;
  if (!zlib_stream_.inflate(scratch_.view(), expected) || zlib_stream_.output().size() != expected) [[unlikely]]
    return fail(SessionError::Protocol, "a Zlib rectangle's data is damaged");
  pixels_.clear();
  if (!pixels_.resize(uint64_t{w} * h)) [[unlikely]] return fail(SessionError::OutOfMemory);
  const ConstByteView data = zlib_stream_.output();
  for (uint64_t i = 0; i < uint64_t{w} * h; ++i) pixels_[i] = format_.to_argb(data.subview(i * bpp, bpp));
  return put_pixels(x, y, w, h, pixels_.view());
}

bool VncSession::zrle(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  uint32_t length = 0;
  if (!read_be32(&length)) return false;
  // The most a rectangle can decompress to: per pixel a CPIXEL and a run byte, per tile a subencoding and a palette.
  const uint64_t tiles = uint64_t{(w + 63) / 64} * ((h + 63) / 64);
  const uint64_t bound = uint64_t{w} * h * (format_.cpixel_bytes() + 1) + tiles * (1 + 127 * 4) + 1024;
  if (length > bound + 1024 * 1024) [[unlikely]] return fail(SessionError::Protocol, "a ZRLE rectangle is longer than its picture could be");
  scratch_.clear();
  if (!read_append(&scratch_, length)) return false;
  if (!zrle_stream_.inflate(scratch_.view(), bound)) [[unlikely]] return fail(SessionError::Protocol, "a ZRLE rectangle's data is damaged");
  pixels_.clear();
  if (!pixels_.resize(uint64_t{w} * h)) [[unlikely]] return fail(SessionError::OutOfMemory);
  uint64_t consumed = 0;
  if (!decode_zrle(zrle_stream_.output(), w, h, format_, pixels_.view(), &consumed) || consumed != zrle_stream_.output().size()) [[unlikely]]
    return fail(SessionError::Protocol, "a ZRLE rectangle's data is damaged");
  return put_pixels(x, y, w, h, pixels_.view());
}

bool VncSession::tight_length(uint32_t* out) {
  uint8_t b = 0;
  if (!read_u8(&b)) return false;
  uint32_t length = b & 0x7Fu;
  if (b & 0x80) {
    if (!read_u8(&b)) return false;
    length |= uint32_t{b & 0x7Fu} << 7;
    if (b & 0x80) {
      if (!read_u8(&b)) return false;
      length |= uint32_t{b} << 14;
    }
  }
  *out = length;
  return true;
}

bool VncSession::tight_data(uint32_t stream, uint64_t size, ByteBuffer* out) {
  out->clear();
  if (size < 12) return read_append(out, size);   // (small data is sent as it is)
  uint32_t length = 0;
  if (!tight_length(&length)) return false;
  scratch_.clear();
  if (!read_append(&scratch_, length)) return false;
  if (!tight_streams_[stream].inflate(scratch_.view(), size) || tight_streams_[stream].output().size() != size) [[unlikely]]
    return fail(SessionError::Protocol, "a Tight rectangle's data is damaged");
  if (!out->append(tight_streams_[stream].output())) [[unlikely]] return fail(SessionError::OutOfMemory);
  return true;
}

bool VncSession::tight(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
  uint8_t control = 0;
  if (!read_u8(&control)) return false;
  for (uint32_t i = 0; i < 4; ++i)
    if (control & (1u << i)) tight_streams_[i].reset();
  const uint32_t kind = control >> 4;
  const uint32_t tp = format_.tpixel_bytes();
  pixels_.clear();
  if (kind == 8) {   // fill
    uint8_t p[4];
    if (!read(ByteView(p, tp))) return false;
    return fill(x, y, w, h, format_.tpixel_to_argb(ConstByteView(p, tp)));
  }
  if (kind == 9) {   // JPEG
    uint32_t length = 0;
    if (!tight_length(&length)) return false;
    ByteBuffer jpeg(allocator());
    if (!read_append(&jpeg, length)) return false;
    hardware::JpegDecoder decoder(allocator());
    if (!decoder.decode(jpeg.view()) || decoder.width() != w || decoder.height() != h) [[unlikely]]
      return fail(SessionError::Protocol, "a Tight rectangle's JPEG picture is damaged");
    if (!pixels_.resize(uint64_t{w} * h) || !decoder.output_bgra(pixels_.view().data(), w)) [[unlikely]] return fail(SessionError::OutOfMemory);
    return put_pixels(x, y, w, h, pixels_.view());
  }
  if (kind > 9) [[unlikely]] return fail(SessionError::Protocol, "a Tight rectangle uses a compression this viewer did not ask for");
  // Basic compression: a zlib stream, perhaps a filter.
  const uint32_t stream = kind & 3;
  uint8_t filter = kTightCopy;
  if ((kind & 4) && !read_u8(&filter)) return false;
  if (filter > kTightGradient) [[unlikely]] return fail(SessionError::Protocol, "a Tight rectangle uses an unknown filter");
  uint32_t palette[256];
  uint32_t palette_size = 0;
  if (filter == kTightPalette) {
    uint8_t n = 0;
    if (!read_u8(&n)) return false;
    palette_size = uint32_t{n} + 1;
    if (palette_size < 2) [[unlikely]] return fail(SessionError::Protocol, "a Tight palette has one colour");
    scratch_.clear();
    if (!read_append(&scratch_, uint64_t{palette_size} * tp)) return false;
    for (uint32_t i = 0; i < palette_size; ++i) palette[i] = format_.tpixel_to_argb(scratch_.view().subview(uint64_t{i} * tp, tp));
  }
  const uint64_t size = tight_data_size(w, h, format_, filter, palette_size);
  ByteBuffer data(allocator());
  if (!tight_data(stream, size, &data)) return false;
  if (!pixels_.resize(uint64_t{w} * h)) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (!tight_unfilter(data.view(), w, h, format_, filter, ArrayView<const uint32_t>(palette, palette_size), pixels_.view(), allocator())) [[unlikely]]
    return fail(SessionError::Protocol, "a Tight rectangle's data is damaged");
  return put_pixels(x, y, w, h, pixels_.view());
}

bool VncSession::cursor(uint32_t hot_x, uint32_t hot_y, uint32_t w, uint32_t h) {
  if (w == 0 || h == 0) {
    hide_cursor();
    return true;
  }
  if (w > kMaxCursorSide || h > kMaxCursorSide) [[unlikely]] return fail(SessionError::Protocol, "the VNC server's pointer is too large");
  const uint32_t bpp = format_.bytes();
  const uint64_t pixel_bytes = uint64_t{w} * h * bpp, mask_row = (w + 7) / 8;
  scratch_.clear();
  if (!read_append(&scratch_, pixel_bytes + mask_row * h)) return false;
  pixels_.clear();
  if (!pixels_.resize(uint64_t{w} * h)) [[unlikely]] return fail(SessionError::OutOfMemory);
  const ConstByteView data = scratch_.view();
  for (uint32_t yy = 0; yy < h; ++yy)
    for (uint32_t xx = 0; xx < w; ++xx) {
      const uint64_t i = uint64_t{yy} * w + xx;
      const bool shown = (data[pixel_bytes + yy * mask_row + xx / 8] >> (7 - xx % 8)) & 1;
      pixels_[i] = shown ? format_.to_argb(data.subview(i * bpp, bpp)) : 0;
    }
  set_cursor(pixels_.view().data(), w, h, hot_x, hot_y);
  return true;
}

bool VncSession::resize_framebuffer(uint32_t w, uint32_t h) {
  kernel::ScopedMutex lock(framebuffer().mutex());
  if (framebuffer().width() == w && framebuffer().height() == h) return true;
  if (!framebuffer().resize(w, h)) [[unlikely]] return fail(SessionError::OutOfMemory);
  return true;
}

bool VncSession::extended_desktop_size(uint32_t reason, uint32_t status, uint32_t w, uint32_t h) {
  uint8_t head[4];
  if (!read(ByteView(head, 4))) return false;
  const uint32_t count = head[0];
  screens_.clear();
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t s[16];
    if (!read(ByteView(s, 16))) return false;
    ByteReader r{ConstByteView(s, 16)};
    Screen screen;
    screen.id = r.be32();
    screen.x = r.be16();
    screen.y = r.be16();
    screen.width = r.be16();
    screen.height = r.be16();
    screen.flags = r.be32();
    if (!screens_.push_back(screen)) [[unlikely]] return fail(SessionError::OutOfMemory);
  }
  __atomic_store_n(&can_resize_, true, __ATOMIC_RELEASE);
  if (reason == 1 && status != 0) return true;   // (our SetDesktopSize was refused: the size stays)
  uint32_t fw, fh;
  {
    kernel::ScopedMutex lock(framebuffer().mutex());
    fw = framebuffer().width();
    fh = framebuffer().height();
  }
  if (fw == w && fh == h) return true;
  full_update_ = true;
  return resize_framebuffer(w, h);
}

bool VncSession::colour_map() {
  uint8_t head[5];
  if (!read(ByteView(head, 5))) return false;
  const uint32_t first = (uint32_t{head[1]} << 8) | head[2], count = (uint32_t{head[3]} << 8) | head[4];
  for (uint32_t i = 0; i < count; ++i) {
    uint8_t c[6];
    if (!read(ByteView(c, 6))) return false;
    if (first + i < 256) colour_map_[first + i] = 0xFF000000u | (uint32_t{c[0]} << 16) | (uint32_t{c[2]} << 8) | c[4];   // (the top bytes of the 16-bit channels)
  }
  return true;
}

bool VncSession::cut_text() {
  uint8_t head[7];
  if (!read(ByteView(head, 7))) return false;
  const uint32_t length = (uint32_t{head[3]} << 24) | (uint32_t{head[4]} << 16) | (uint32_t{head[5]} << 8) | head[6];
  if ((length & 0x80000000u) && asked_extended_clipboard_) return extended_cut_text(0u - length);   // (the extended form: minus its length)
  if (length > kMaxCutText) [[unlikely]] return fail(SessionError::Protocol, "the VNC server's clipboard text is too long");   // (also a negative length not asked for)
  scratch_.clear();
  if (!read_append(&scratch_, length)) return false;
  if (!settings().clipboard) return true;
  ByteBuffer utf8(allocator());
  if (!latin1_to_utf8(scratch_.view(), &utf8)) [[unlikely]] return fail(SessionError::OutOfMemory);
  clipboard_from_server(StringView(reinterpret_cast<const char*>(utf8.view().data()), utf8.size()));
  return true;
}

// The Extended Clipboard's messages from the server (rfbproto: Extended Clipboard Pseudo-Encoding): its caps, which this end answers with its
// own (text only); a Notify of what it has, answered with a Request for the text; the text itself (Provide); a Request or a Peek for ours.
bool VncSession::extended_cut_text(uint32_t length) {
  if (length < 4 || length > kMaxExtendedCutText) [[unlikely]] return fail(SessionError::Protocol, "the VNC server's clipboard message is not valid");
  ByteBuffer message(allocator());
  if (!read_append(&message, length)) return false;
  ByteReader r(message.view());
  const uint32_t flags = r.be32();
  const ConstByteView data = r.rest();
  if (flags & clip::kCaps) {
    vnc::ClipboardCaps caps;
    if (!parse_clipboard_caps(data, flags, &caps)) [[unlikely]] return fail(SessionError::Protocol, "the VNC server's clipboard caps are cut short");
    server_clipboard_ = caps;
    __atomic_store_n(&extended_clipboard_, true, __ATOMIC_RELEASE);
    return send_clipboard_caps();
  }
  if (!extended_clipboard()) [[unlikely]] return fail(SessionError::Protocol, "the VNC server used the extended clipboard before saying it has it");
  if (flags & clip::kProvide) {
    ByteBuffer text(allocator());
    bool has_text = false;
    if (!decode_clipboard_provide(data, flags, kMaxClipboardInflated, allocator(), &text, &has_text)) [[unlikely]]
      return fail(SessionError::Protocol, "the VNC server's clipboard data is damaged");
    if (has_text && settings().clipboard) clipboard_from_server(StringView(reinterpret_cast<const char*>(text.view().data()), text.size()));
    return true;
  }
  if (flags & clip::kNotify) {   // the server's clipboard changed: ask for its text, if it has any and takes a Request
    if ((flags & clip::kText) && (server_clipboard_.flags & clip::kRequest) && settings().clipboard) return send_clipboard_action(clip::kRequest | clip::kText);
    return true;
  }
  if (flags & clip::kRequest) {   // the text (if it was asked for and this end has some), and nothing for formats this end does not have
    if (!(server_clipboard_.flags & clip::kProvide)) return true;
    return send_clipboard_provide_for(flags);
  }
  if (flags & clip::kPeek) {   // what this end has: text, or nothing
    if (!(server_clipboard_.flags & clip::kNotify)) return true;
    return send_clipboard_action(clip::kNotify | (have_local_clipboard_ ? clip::kText : 0));
  }
  return true;   // (actions of later versions of the extension)
}

// Our caps: text only, as UTF-8, the actions Request, Peek, Notify and Provide, and the text sent unasked up to kMaxCutText bytes.
bool VncSession::send_clipboard_caps() {
  uint8_t sizes[4];
  ByteWriter w{ByteView(sizes, 4)};
  w.be32(kMaxCutText);
  ByteBuffer message(allocator());
  if (!encode_clipboard_message(clip::kCaps | clip::kRequest | clip::kPeek | clip::kNotify | clip::kProvide | clip::kText, w.written(), &message)) [[unlikely]]
    return fail(SessionError::OutOfMemory);
  return write(message.view());
}

bool VncSession::send_clipboard_action(uint32_t flags) {
  ByteBuffer message(allocator());
  if (!encode_clipboard_message(flags, ConstByteView(), &message)) [[unlikely]] return fail(SessionError::OutOfMemory);
  return write(message.view());
}

// A Provide for a Request of `requested` formats: the text when it was asked for and this end has some, otherwise a Provide of no format (the
// server learns this end has none of those).
bool VncSession::send_clipboard_provide_for(uint32_t requested) {
  const bool text = (requested & clip::kText) && have_local_clipboard_;
  ByteBuffer message(allocator());
  if (!encode_clipboard_provide(local_clipboard_.view(), text, allocator(), &message)) [[unlikely]] return fail(SessionError::OutOfMemory);
  return write(message.view());
}

// --- input ---------------------------------------------------------------------------------------------------------------------------------

bool VncSession::send_key(uint32_t keysym, uint32_t qemu_keycode, bool down) {
  if (qemu_keys_ && qemu_keycode) {
    uint8_t m[12];
    ByteWriter w{ByteView(m, 12)};
    w.u8(kQemuClientMessage);
    w.u8(0);   // (the extended key event)
    w.be16(down ? 1 : 0);
    w.be32(keysym);
    w.be32(qemu_keycode);
    return write_input(w.written());
  }
  if (keysym == 0) return true;
  uint8_t m[8];
  ByteWriter w{ByteView(m, 8)};
  w.u8(kKeyEvent);
  w.u8(down ? 1 : 0);
  w.be16(0);
  w.be32(keysym);
  return write_input(w.written());
}

// Input, counted for the flow control.
bool VncSession::write_input(ConstByteView data) {
  input_bytes_ += data.size();
  return write(data);
}

bool VncSession::flush_held_pointer() {
  pointer_held_ = false;
  return send_pointer(held_x_, held_y_, held_mask_, held_extended_);
}

// A PointerEvent; with back or forward held (`extended`) and the server's ExtendedMouseButtons answer, the extended one: bit 7 of the mask
// marks it, and a byte with those buttons follows. (Without that answer they are not sent: bit 7 must stay 0.)
bool VncSession::send_pointer(int32_t x, int32_t y, uint8_t mask, uint8_t extended) {
  uint32_t fw, fh;
  {
    kernel::ScopedMutex lock(framebuffer().mutex());
    fw = framebuffer().width();
    fh = framebuffer().height();
  }
  const int32_t max_x = fw ? static_cast<int32_t>(fw) - 1 : 0, max_y = fh ? static_cast<int32_t>(fh) - 1 : 0;
  x = x < 0 ? 0 : x > max_x ? max_x : x;
  y = y < 0 ? 0 : y > max_y ? max_y : y;
  const bool extended_form = extended != 0 && extended_mouse_buttons();
  uint8_t m[7];
  ByteWriter w{ByteView(m, 7)};
  w.u8(kPointerEvent);
  w.u8(static_cast<uint8_t>((mask & 0x7F) | (extended_form ? 0x80 : 0)));
  w.be16(static_cast<uint16_t>(x));
  w.be16(static_cast<uint16_t>(y));
  if (extended_form) w.u8(extended);
  extended_sent_ = extended;
  return write_input(w.written());
}

// SetDesktopSize (the ExtendedDesktopSize extension): one screen covering the desktop, keeping the id and flags of the server's first screen.
bool VncSession::send_desktop_size(uint32_t width, uint32_t height) {
  Screen screen;
  if (screens_.count()) screen = screens_[0];
  uint8_t m[24];
  ByteWriter w{ByteView(m, 24)};
  w.u8(kSetDesktopSize);
  w.u8(0);
  w.be16(static_cast<uint16_t>(width));
  w.be16(static_cast<uint16_t>(height));
  w.u8(1);
  w.u8(0);
  w.be32(screen.id);
  w.be16(0);
  w.be16(0);
  w.be16(static_cast<uint16_t>(width));
  w.be16(static_cast<uint16_t>(height));
  w.be32(screen.flags);
  return write(w.written());
}

bool VncSession::send_input(const InputEvent& event) {
  // The flow control: with more input unconfirmed than kMaxInputInFlight, a movement that changes no button waits for the next fence answer
  // (a later one replaces it); other input sends the waiting movement first, so that the order stays. (RemoteSession's queue already folds
  // movements that wait in it together; this folds those that come one at a time faster than the server takes them.)
  if (event.kind == InputEvent::Kind::Pointer && fence_out_ && input_bytes_ - input_confirmed_ > kMaxInputInFlight &&
      vnc_buttons(event.buttons) == buttons_ && vnc_extended_buttons(event.buttons) == extended_sent_) {
    pointer_held_ = true;
    held_x_ = event.x;
    held_y_ = event.y;
    held_mask_ = buttons_;
    held_extended_ = extended_sent_;
    kernel::ScopedMutex lock(stats_mutex_);
    ++stats_.pointer_coalesced;
    return true;
  }
  const bool input = event.kind != InputEvent::Kind::Refresh && event.kind != InputEvent::Kind::Resize && event.kind != InputEvent::Kind::Visible;
  if (input && pointer_held_ && !flush_held_pointer()) return false;
  const uint64_t before = input_bytes_;
  if (!send_input_event(event)) return false;
  // Input went out: a fence after it (if none is in flight), whose answer confirms it.
  return input_bytes_ == before || send_latency_fence();
}

bool VncSession::send_input_event(const InputEvent& event) {
  switch (event.kind) {
    case InputEvent::Kind::Key: {
      if (event.usage == 0) return true;
      uint32_t keysym;
      if (event.pressed) {
        keysym = hid_to_keysym(event.usage, event.modifiers);
        pressed_keysym_[event.usage] = keysym;
      } else {   // the release sends what the press sent, whatever the modifiers say now
        keysym = pressed_keysym_[event.usage] ? pressed_keysym_[event.usage] : hid_to_keysym(event.usage, event.modifiers);
        pressed_keysym_[event.usage] = 0;
      }
      return send_key(keysym, hid_to_qemu_keycode(event.usage), event.pressed);
    }
    case InputEvent::Kind::Pointer:
      buttons_ = vnc_buttons(event.buttons);
      return send_pointer(event.x, event.y, buttons_, vnc_extended_buttons(event.buttons));
    case InputEvent::Kind::Wheel: {
      const uint8_t held = vnc_buttons(event.buttons), held_extended = vnc_extended_buttons(event.buttons);
      auto clicks = [&](int32_t n, uint8_t bit) {
        uint32_t count = static_cast<uint32_t>(n < 0 ? -static_cast<int64_t>(n) : n);
        count = count > kWheelClicksLimit ? kWheelClicksLimit : count;
        for (uint32_t i = 0; i < count; ++i)
          if (!send_pointer(event.x, event.y, static_cast<uint8_t>(held | bit), held_extended) || !send_pointer(event.x, event.y, held, held_extended)) return false;
        return true;
      };
      return clicks(event.vertical, event.vertical > 0 ? 8 : 16) && clicks(event.horizontal, event.horizontal > 0 ? 64 : 32);
    }
    case InputEvent::Kind::Character: {
      const uint32_t keysym = codepoint_to_keysym(event.value);
      if (keysym == 0) return true;
      const bool qemu = qemu_keys_;
      qemu_keys_ = false;   // (a character has no key of its own: the plain key event, which servers translate by keysym)
      const bool ok = send_key(keysym, 0, true) && send_key(keysym, 0, false);
      qemu_keys_ = qemu;
      return ok;
    }
    case InputEvent::Kind::CtrlAltDel:
      return send_key(0xFFE3, 0x1D, true) && send_key(0xFFE9, 0x38, true) && send_key(0xFFFF, 0xD3, true) && send_key(0xFFFF, 0xD3, false) &&
             send_key(0xFFE9, 0x38, false) && send_key(0xFFE3, 0x1D, false);
    case InputEvent::Kind::Locks: {
      // Without QEMU's LED state there is no knowing what the server's locks are: nothing is pressed (a press could as well turn one off).
      if (!led_known_) return true;
      const bool want_caps = event.value & 1, want_num = event.value & 2, want_scroll = event.value & 4;
      if (want_caps != ((leds_ & 4) != 0) && !(send_key(0xFFE5, 0x3A, true) && send_key(0xFFE5, 0x3A, false))) return false;
      if (want_num != ((leds_ & 2) != 0) && !(send_key(0xFF7F, 0x45, true) && send_key(0xFF7F, 0x45, false))) return false;
      if (want_scroll != ((leds_ & 1) != 0) && !(send_key(0xFF14, 0x46, true) && send_key(0xFF14, 0x46, false))) return false;
      // What the presses made of them, until the server's next LED state says otherwise: a second sync before that does not press them again.
      leds_ = static_cast<uint8_t>((want_caps ? 4 : 0) | (want_num ? 2 : 0) | (want_scroll ? 1 : 0));
      return true;
    }
    case InputEvent::Kind::Resize: return protocol_can_resize() ? send_desktop_size(event.value, event.value2) : true;
    case InputEvent::Kind::Refresh: return request_update(false);
    case InputEvent::Kind::Visible:
      visible_ = event.value != 0;
      // Continuous updates stop while nothing is shown, and start again when it is.
      if (!visible_) return !continuous_on_ || enable_continuous(false);
      if (continuous_updates_supported() && !continuous_on_ && !continuous_refused_) {
        update_wanted_ = false;
        return enable_continuous(true);
      }
      if (update_wanted_) {
        update_wanted_ = false;
        return request_update(true);
      }
      return true;
  }
  return true;
}

bool VncSession::send_clipboard(StringView text) {
  const ConstByteView utf8(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  if (extended_clipboard() && (server_clipboard_.flags & clip::kText)) {
    // The Extended Clipboard: kept for a Request, then the text itself if the server takes it unasked at this size, else a Notify that there is
    // text (the server asks for it when it wants it).
    local_clipboard_.clear();
    if (!local_clipboard_.append(utf8)) [[unlikely]] return fail(SessionError::OutOfMemory);
    have_local_clipboard_ = true;
    uint64_t lines = 0;
    for (const uint8_t c : utf8) lines += c == '\n';
    const uint64_t size = utf8.size() + lines + 1;   // (as it is sent: CR LF line ends and a NUL)
    if ((server_clipboard_.flags & clip::kProvide) && size <= server_clipboard_.max_size(0)) return send_clipboard_provide_for(clip::kText);
    if (server_clipboard_.flags & clip::kNotify) return send_clipboard_action(clip::kNotify | clip::kText);
    // (a server that takes neither: the Latin-1 message below)
  }
  ByteBuffer latin1(allocator());
  if (!utf8_to_latin1(utf8, &latin1)) [[unlikely]] return fail(SessionError::OutOfMemory);
  if (latin1.size() > kMaxCutText) return true;   // (too long to send: the server keeps what it had)
  uint8_t head[8];
  ByteWriter w{ByteView(head, 8)};
  w.u8(kClientCutText);
  w.u8(0);
  w.be16(0);
  w.be32(static_cast<uint32_t>(latin1.size()));
  return write_input(w.written()) && write_input(latin1.view());
}

UniquePointer<RemoteSession> make_vnc_session(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host) {
  UniquePointer<VncSession> made = UniquePointer<VncSession>::make(allocator, allocator, environment, host);
  return UniquePointer<RemoteSession>(util::move(made));
}

}  // namespace network::remote
