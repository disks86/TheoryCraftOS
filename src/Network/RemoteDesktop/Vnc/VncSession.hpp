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
// and forward buttons), the Extended Clipboard (UTF-8 text), QEMU's extended key event, LED state and audio, and TigerVNC's Fence and
// ContinuousUpdates. See docs/RemoteDesktop.md.
//
// Fence and ContinuousUpdates (rfbproto), used as TigerVNC's viewer uses them: both are asked for in SetEncodings. Once the server has said it
// has continuous updates (its first EndOfContinuousUpdates) and the first update is in, they are enabled for the whole framebuffer, and from
// then on the server sends what changes without being asked: no incremental FramebufferUpdateRequest is sent (only a full one after a resize,
// which servers must still answer). A new desktop size enables them again for the new area; a hidden view disables them (and enables them when it
// is shown again); a server that ends them unasked gets requests again. A fence from the server that asks for an answer is answered at once
// with the same payload and the flags this end honours (BlockBefore, BlockAfter, SyncNext: the messages are decoded one after the other and the
// answer goes before anything after the fence is read), its unknown flags cleared. This end sends fences of its own (Request|BlockBefore, an
// 8-byte payload) after input and after each update while continuous updates run: their round trip is the latency (statistics()), and they
// bound the input in flight: while more than kMaxInputInFlight bytes of input have gone out that the server has not confirmed taking (by
// answering a later fence), pointer movements that change no button are folded into the latest one, which goes when the next answer comes.
//
// QEMU audio (settings().sound with a mixer in the environment, like RDP's "Play Remote Sound"): the pseudo-encoding is asked for; when the server
// answers with its empty rectangle, the format (16-bit signed stereo at the mixer's rate) is set and capture enabled. The audio data goes to an
// audio::AudioStream of the mixer; the end of a stream lets it play out.
#pragma once
#include "Network/RemoteDesktop/RemoteSession.hpp"
#include "Network/RemoteDesktop/Vnc/VncDecoders.hpp"

namespace audio {
class AudioStream;
}

namespace network::remote {

namespace vnc {
// Encoding numbers (RFC 6143 7.7, 7.8; the IANA registry).
constexpr int32_t kRaw = 0, kCopyRect = 1, kRre = 2, kHextile = 5, kZlib = 6, kTight = 7, kZrle = 16;
constexpr int32_t kCursor = -239, kDesktopSize = -223, kLastRect = -224, kExtendedDesktopSize = -308, kQemuExtendedKey = -258, kQemuLedState = -261;
constexpr int32_t kExtendedMouseButtons = -316, kExtendedClipboard = static_cast<int32_t>(0xC0A1E5CEu);
constexpr int32_t kCompressLevel0 = -256, kQualityLevel0 = -32;
constexpr int32_t kQemuAudio = -259, kFence = -312, kContinuousUpdates = -313;
// The Fence message's flags (rfbproto: ClientFence / ServerFence) and the most payload it carries.
namespace fence {
constexpr uint32_t kBlockBefore = 1u << 0, kBlockAfter = 1u << 1, kSyncNext = 1u << 2, kRequest = 1u << 31;
constexpr uint32_t kKnown = kBlockBefore | kBlockAfter | kSyncNext;   // what this end honours when it answers
constexpr uint32_t kMaxPayload = 64;
}  // namespace fence
// QEMU audio: the operations of the client and server messages (message 255, submessage 1) and the sample formats.
namespace qemu_audio {
constexpr uint16_t kEnable = 0, kDisable = 1, kSetFormat = 2;          // client
constexpr uint16_t kEnd = 0, kBegin = 1, kData = 2;                    // server
constexpr uint8_t kU8 = 0, kS8 = 1, kU16 = 2, kS16 = 3, kU32 = 4, kS32 = 5;
}  // namespace qemu_audio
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
    uint64_t fences_answered = 0;  // the server's fence requests answered
    uint64_t fence_round_trips = 0;// this end's fences the server answered
    uint32_t round_trip_ms = 0;    // the last of those round trips
    uint64_t pointer_coalesced = 0;// pointer movements folded into a later one (input flow control)
    uint64_t audio_bytes = 0;      // QEMU audio data played
    uint32_t audio_streams = 0;    // QEMU audio streams begun
  };
  static constexpr int32_t kEncodingBits[] = {vnc::kRaw, vnc::kCopyRect, vnc::kRre, vnc::kHextile, vnc::kZlib, vnc::kTight, vnc::kZrle, vnc::kCursor, vnc::kDesktopSize,
                                              vnc::kExtendedDesktopSize, vnc::kLastRect, vnc::kQemuExtendedKey, vnc::kQemuLedState, vnc::kExtendedMouseButtons,
                                              vnc::kQemuAudio};
  // Input bytes that may be out unconfirmed before pointer movements are folded together (with fences).
  static constexpr uint64_t kMaxInputInFlight = 2048;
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
  // The server sent a fence (it has the extension); it said it has continuous updates; they are on now; its QEMU audio was enabled.
  bool fence_supported() const { return __atomic_load_n(&fence_supported_, __ATOMIC_ACQUIRE); }
  bool continuous_updates_supported() const { return __atomic_load_n(&continuous_supported_, __ATOMIC_ACQUIRE); }
  bool continuous_updates() const { return __atomic_load_n(&continuous_on_, __ATOMIC_ACQUIRE); }
  bool audio_enabled() const { return __atomic_load_n(&audio_enabled_, __ATOMIC_ACQUIRE); }

 private:
  enum class Outcome : uint8_t { Ok, Retry, Fail };
  struct Screen {
    uint32_t id = 0, flags = 0;
    uint16_t x = 0, y = 0, width = 0, height = 0;
  };

  void protocol_main() override;
  bool send_input(const InputEvent& event) override;
  bool send_input_event(const InputEvent& event);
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
  bool server_fence();
  bool end_of_continuous_updates();
  bool qemu_server_message();
  void open_audio_stream();
  bool enable_audio();
  bool send_fence(uint32_t flags, ConstByteView payload);
  bool send_latency_fence();
  bool enable_continuous(bool enable);
  bool write_input(ConstByteView data);
  bool flush_held_pointer();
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
  // Fence and ContinuousUpdates: asked for; (atomic) the server has them; they are on, for this area; the EndOfContinuousUpdates still to come
  // for this end's disables; the server ended them unasked (they are not enabled again).
  bool asked_fence_ = false, asked_continuous_ = false, fence_supported_ = false, continuous_supported_ = false, continuous_on_ = false;
  bool continuous_refused_ = false;
  uint32_t pending_ends_ = 0;
  uint16_t region_width_ = 0, region_height_ = 0;
  // This end's fence in flight: its number, when it went, and how much input had gone before it. The input sent, and how much of it the
  // server has confirmed (by answering a fence sent after it).
  bool fence_out_ = false;
  uint32_t fence_sequence_ = 0;
  uint64_t fence_sent_ms_ = 0, fence_input_mark_ = 0;
  uint64_t input_bytes_ = 0, input_confirmed_ = 0;
  // A pointer movement held back by the flow control (sent with the next fence answer, or before any other input).
  bool pointer_held_ = false;
  int32_t held_x_ = 0, held_y_ = 0;
  uint8_t held_mask_ = 0, held_extended_ = 0, extended_sent_ = 0;
  // QEMU audio: asked for, (atomic) enabled, the stream it plays into.
  bool asked_audio_ = false, audio_enabled_ = false;
  SharedPointer<audio::AudioStream> audio_stream_;
  uint32_t pressed_keysym_[256] = {};    // what a key's press sent, for its release
  uint32_t colour_map_[256] = {};
  mutable kernel::Mutex stats_mutex_;
  Statistics stats_;
};

UniquePointer<RemoteSession> make_vnc_session(allocators::IAllocator& allocator, const SessionEnvironment& environment, ISessionHost& host);

}  // namespace network::remote
