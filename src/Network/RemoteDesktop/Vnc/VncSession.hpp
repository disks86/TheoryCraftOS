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

// A VNC viewer's side of the Remote Framebuffer protocol (RFC 6143): versions 3.3, 3.7 and 3.8; the security types None, VNC
// authentication, VeNCrypt (Plain, X509None, X509Vnc, X509Plain, and with anonymous TLS TLSNone, TLSVnc, TLSPlain) and the old anonymous "TLS"
// type (18, Vino's and gtk-vnc's); the encodings Raw, CopyRect, RRE, Hextile, Zlib, ZRLE and Tight (with JPEG); the pseudo-encodings Cursor,
// DesktopSize, ExtendedDesktopSize (with SetDesktopSize), LastRect, the Tight compression and quality levels, ExtendedMouseButtons (the back
// and forward buttons), the Extended Clipboard (UTF-8 text), and QEMU's extended key event and LED state. See docs/RemoteDesktop.md.
#pragma once
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Network/RemoteDesktop/Vnc/VncDecoders.hpp"

namespace network::remote {

namespace vnc {
// Encoding numbers (RFC 6143 7.7, 7.8; the IANA registry).
constexpr int32_t kRaw = 0, kCopyRect = 1, kRre = 2, kHextile = 5, kZlib = 6, kTight = 7, kZrle = 16;
constexpr int32_t kCursor = -239, kDesktopSize = -223, kLastRect = -224, kExtendedDesktopSize = -308, kQemuExtendedKey = -258, kQemuLedState = -261;
constexpr int32_t kExtendedMouseButtons = -316, kExtendedClipboard = static_cast<int32_t>(0xC0A1E5CEu);
constexpr int32_t kCompressLevel0 = -256, kQualityLevel0 = -32;
// Security types.
constexpr uint8_t kSecurityNone = 1, kSecurityVnc = 2, kSecurityTls = 18, kSecurityVencrypt = 19;
constexpr uint32_t kVencryptPlain = 256, kVencryptTlsNone = 257, kVencryptTlsVnc = 258, kVencryptTlsPlain = 259, kVencryptX509None = 260,
                   kVencryptX509Vnc = 261, kVencryptX509Plain = 262;
// The VNC authentication response: the challenge encrypted with DES under the password (at most 8 characters, each byte's bits reversed).
void vnc_auth_response(StringView password, const uint8_t challenge[16], uint8_t response[16]);
}  // namespace vnc

class VncSession final : public RemoteSession {
 public:
  VncSession(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host);
  ~VncSession();

  // The encodings to ask for, best first, instead of the usual list (for tests and a viewer's settings: Tight's JPEG makes the picture
  // lossy, so a test that compares pictures leaves the quality level out). Before start(). At most kMaxEncodings.
  static constexpr uint32_t kMaxEncodings = 32;
  void set_encodings(ArrayView<const int32_t> encodings);
  // What the session saw, for tests and the status bar.
  struct Statistics {
    uint64_t updates = 0, rectangles = 0;
    uint32_t encodings_seen = 0;   // bit n: encoding n of kEncodingBits arrived
  };
  static constexpr int32_t kEncodingBits[] = {vnc::kRaw, vnc::kCopyRect, vnc::kRre, vnc::kHextile, vnc::kZlib, vnc::kTight, vnc::kZrle, vnc::kCursor, vnc::kDesktopSize,
                                              vnc::kExtendedDesktopSize, vnc::kLastRect, vnc::kQemuExtendedKey, vnc::kQemuLedState, vnc::kExtendedMouseButtons};
  Statistics statistics() const;
  // The RFB version agreed (3, 7 or 8 for 3.3, 3.7, 3.8) and the security type used (with VeNCrypt's subtype); 0 before.
  uint32_t minor_version() const { return __atomic_load_n(&minor_, __ATOMIC_ACQUIRE); }
  uint32_t security_type() const { return __atomic_load_n(&security_, __ATOMIC_ACQUIRE); }
  // The type chosen inside the old "TLS" type (18): None or VNC authentication; 0 otherwise.
  uint32_t inner_security_type() const { return __atomic_load_n(&inner_security_, __ATOMIC_ACQUIRE); }
  // The server answered the ExtendedMouseButtons pseudo-encoding (the back and forward buttons are sent), and sent its Extended Clipboard caps
  // (the clipboard goes as UTF-8).
  bool extended_mouse_buttons() const { return __atomic_load_n(&extended_buttons_, __ATOMIC_ACQUIRE); }
  bool extended_clipboard() const { return __atomic_load_n(&extended_clipboard_, __ATOMIC_ACQUIRE); }

 private:
  enum class Outcome : uint8_t { Ok, Retry, Fail };
  struct Screen {
    uint32_t id = 0, flags = 0;
    uint16_t x = 0, y = 0, width = 0, height = 0;
  };

  void protocol_main() override;
  bool send_input(const InputEvent& event) override;
  bool send_clipboard(StringView text) override;
  bool protocol_can_resize() const override { return __atomic_load_n(&can_resize_, __ATOMIC_ACQUIRE); }

  Outcome handshake();
  Outcome security_3_3();
  Outcome security_list();
  Outcome vnc_authentication();
  Outcome vencrypt();
  Outcome anonymous_tls();
  Outcome plain_authentication();
  Outcome security_result(bool after_none);
  bool read_reason(String* out);
  bool initialise();
  bool send_setup();
  bool run_messages();

  bool framebuffer_update();
  bool rectangle(int32_t encoding, uint32_t x, uint32_t y, uint32_t w, uint32_t h, bool* last);
  bool raw(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  bool copy_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  bool rre(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  bool hextile(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  bool zlib(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  bool zrle(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  bool tight(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
  bool tight_length(uint32_t* out);
  bool tight_data(uint32_t stream, uint64_t size, ByteBuffer* out);
  bool cursor(uint32_t hot_x, uint32_t hot_y, uint32_t w, uint32_t h);
  bool extended_desktop_size(uint32_t reason, uint32_t status, uint32_t w, uint32_t h);
  bool resize_framebuffer(uint32_t w, uint32_t h);
  bool colour_map();
  bool cut_text();
  bool extended_cut_text(uint32_t length);
  bool send_clipboard_caps();
  bool send_clipboard_provide_for(uint32_t requested);
  bool send_clipboard_action(uint32_t flags);
  bool read_pixel(uint32_t* argb);
  bool put_pixels(uint32_t x, uint32_t y, uint32_t w, uint32_t h, ArrayView<const uint32_t> pixels);
  bool fill(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t argb);

  bool request_update(bool incremental);
  bool send_key(uint32_t keysym, uint32_t qemu_keycode, bool down);
  bool send_pointer(int32_t x, int32_t y, uint8_t mask, uint8_t extended = 0);
  bool send_desktop_size(uint32_t width, uint32_t height);
  void seen(int32_t encoding);

  vnc::PixelFormat format_;
  int32_t encodings_[kMaxEncodings] = {};
  uint32_t encoding_count_ = 0;   // 0: the usual list
  vnc::ZlibStream zlib_stream_, zrle_stream_;
  vnc::ZlibStream tight_streams_[4];
  ByteBuffer scratch_;            // compressed data, decoded pixels
  List<uint32_t> pixels_;
  List<Screen> screens_;
  uint32_t minor_ = 0, security_ = 0, inner_security_ = 0;
  bool avoid_vencrypt_ = false;          // the server's VeNCrypt offered nothing usable: the next connection takes another type
  bool auth_failed_ = false;             // the last try's password was refused
  uint32_t auth_tries_ = 0;
  CredentialFields fields_ = CredentialFields::Password;
  bool can_resize_ = false;              // (atomic) the server announced ExtendedDesktopSize
  bool qemu_keys_ = false, led_known_ = false, visible_ = true, update_wanted_ = false, full_update_ = false;
  uint8_t offered_ = 0;                  // the plain security types the server's list had besides VeNCrypt: 1 None, 2 VNC authentication
  bool size_asked_ = false;             // the settings' size was asked for (once the server said it can change its size)
  uint8_t leds_ = 0;                     // QEMU LED state: 1 scroll, 2 num, 4 caps
  uint8_t buttons_ = 0;                  // what the last pointer event held (VNC bits)
  // ExtendedMouseButtons: asked for in SetEncodings, and (atomic) the server's empty rectangle came, so the extended PointerEvent may be sent
  bool asked_extended_buttons_ = false, extended_buttons_ = false;
  // The Extended Clipboard: asked for, (atomic) the server's caps came, and what they said; the text this end has on its clipboard (for a
  // Request from the server after our Notify)
  bool asked_extended_clipboard_ = false, extended_clipboard_ = false;
  vnc::ClipboardCaps server_clipboard_;
  ByteBuffer local_clipboard_;
  bool have_local_clipboard_ = false;
  uint32_t pressed_keysym_[256] = {};    // what a key's press sent, for its release
  uint32_t colour_map_[256] = {};
  mutable kernel::Mutex stats_mutex_;
  Statistics stats_;
};

UniquePointer<RemoteSession> make_vnc_session(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host);

}  // namespace network::remote
