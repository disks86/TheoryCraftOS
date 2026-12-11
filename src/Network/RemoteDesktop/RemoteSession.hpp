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

// What every remote desktop protocol (RDP: Rdp/RdpSession.hpp, VNC: Vnc/VncSession.hpp) has in common: a connection to a server that
// sends pictures of its screen and takes keys and pointer movements. See docs/RemoteDesktop.md.
//
// A RemoteSession runs on a thread of its own (start()), or on the caller's (run(): the tests). The thread connects, secures the connection,
// signs in and then decodes what the server sends into the framebuffer, sending the input the program queued (key(), pointer(), ...) in
// between. The program learns of changes through ISessionHost::session_changed() and looks with the getters; questions (a password, a
// server whose identity cannot be checked) come to it through the ISessionHost's ask_ functions, which block the session's thread until
// they are answered.
//
// Locks: the framebuffer and the cursor are guarded by the framebuffer's mutex, the queued input, the clipboard, the state and the texts by
// the session's own; neither is held while the other is taken, and neither while a host function is called.
#pragma once
#include "Crypto/Random.hpp"
#include "Crypto/X509.hpp"
#include "Graphics/GraphicsTypes.hpp"
#include "Kernel/Sync.hpp"
#include "Network/HostTrust.hpp"
#include "Network/ServerNetwork.hpp"
#include "Network/Tcp/ITcpSocket.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace kernel {
struct Thread;
}

namespace audio {
class AudioMixer;
class AudioCaptureHub;
}  // namespace audio

namespace filesystem {
class IFileSystem;
}

namespace hardware {
class IPrinter;
class ISerialPort;
class IParallelPort;
}

namespace smartcard {
class SmartCardManager;
}

namespace network {
class TlsSocket;
struct TlsConfig;
}  // namespace network

namespace network::remote::rdp {
class RemoteApps;
}  // namespace network::remote::rdp

namespace network::remote {

class IEasyPrintDriver;
class PrintPrompts;

enum class Protocol : uint8_t { Rdp, Vnc };
constexpr uint16_t kRdpPort = 3389, kVncPort = 5900;
const char* protocol_name(Protocol protocol);   // "RDP", "VNC"
uint16_t default_port(Protocol protocol);

enum class SessionState : uint8_t {
  Idle,            // not started
  Connecting,      // finding the server and opening the connection
  Securing,        // TLS handshake
  Authenticating,  // signing in
  Starting,        // the protocol's own setup after signing in (capabilities, the first picture)
  Connected,       // the server's screen is shown and input goes to it
  Reconnecting,    // the connection was lost and is being made again to the same session (RDP's automatic reconnection)
  Disconnected,    // over: error() says why
};

enum class SessionError : uint8_t {
  None,                  // (Disconnected with None: the server ended the session normally, e.g. the user signed out)
  Unreachable,           // the server could not be found or would not accept a connection
  ConnectionLost,        // the connection broke or went silent in the middle of something
  ServerClosed,          // the server closed the connection without saying why
  Protocol,              // the server sent something that is not valid for the protocol
  Unsupported,           // no protocol version, security type or required feature in common
  AuthenticationFailed,  // the server refused the user name or password
  NoCredentials,         // the server needs a password (or user name) and none was given
  IdentityRejected,      // the server's identity (its certificate) was not accepted
  Tls,                   // the TLS handshake failed
  Licensing,             // RDP: the server wants a client licence this client cannot obtain
  ServerDenied,          // the server refused the session and said why (detail())
  Cancelled,             // disconnect() was called
  OutOfMemory,
};
// A sentence about the error that can stand on its own in a message ("The password was not accepted.").
const char* session_error_text(SessionError error);

// Who signs in. `domain` is RDP's (empty for a local account or one given as "DOMAIN\user" or "user@domain" in `user`).
struct Credentials {
  explicit Credentials(allocators::IAllocator& allocator) : user(allocator), domain(allocator), password(allocator) {}
  String user, domain, password;
  [[nodiscard]] bool assign(const Credentials& other) { return user.assign(other.user.view()) && domain.assign(other.domain.view()) && password.assign(other.password.view()); }
  void wipe() {
    password.wipe();
  }
};

// Which fields a credentials question needs.
enum class CredentialFields : uint8_t {
  Password,              // VNC authentication: a password only
  UserAndPassword,       // VeNCrypt Plain
  DomainUserAndPassword, // RDP
};

// A server whose identity could not be checked against the trusted root certificates (self-signed, as most RDP servers' are, another
// name, expired) or whose certificate is not the one accepted for it before.
struct IdentityQuestion {
  StringView host;
  uint16_t port = 0;
  Protocol protocol = Protocol::Rdp;
  ConstByteView certificate;           // the server's certificate (DER)
  crypto::CertStatus status = crypto::CertStatus::Ok;   // why the root certificates did not vouch for it
  bool changed = false;                // a different certificate was accepted for this server before
  uint8_t fingerprint[32] = {};        // SHA-256 of `certificate`
  bool key_only = false;               // the server showed only a public key, not a certificate (RDP's Standard RDP Security): `certificate`
                                       // holds what it sent and `fingerprint` is of the key; nothing could vouch for it
};

// The user's password has expired and the domain can change it: a new password is asked for (typed twice). `refusal` says, in plain words,
// why the last new password was not taken (empty the first time).
struct PasswordChangeQuestion {
  StringView user, domain;
  StringView refusal;
};

// What a session needs of the program that shows it. Called on the session's thread.
class ISessionHost {
 public:
  // Something changed: the state, the picture (framebuffer().take_damage()), the pointer, the title, the clipboard or the bell. Called
  // often: it must be cheap and must not block (wake the interface's thread and return).
  virtual void session_changed() = 0;
  // The server wants to know who signs in. `credentials` holds what was tried last (or what the session was started with); `failed`: the
  // server refused that. Blocks until the user answers; false if they cancelled.
  virtual bool ask_credentials(CredentialFields fields, bool failed, Credentials* credentials) = 0;
  // The server's identity could not be checked (see IdentityQuestion). Blocks until the user answers; true to go on with this server.
  virtual bool ask_identity(const IdentityQuestion& question) = 0;
  // The password has expired (see PasswordChangeQuestion): the new one in `new_password`. Blocks until the user answers; false if they
  // cancelled, or if the host cannot ask (the default).
  virtual bool ask_new_password(const PasswordChangeQuestion& question, String* new_password) {
    (void)question;
    (void)new_password;
    return false;
  }

 protected:
  ~ISessionHost() = default;
};

// The printers a session may offer the remote computer (RDP's printer redirection): a list that may change while it runs. Called on the
// session's thread.
class IRedirectedPrinters {
 public:
  virtual uint32_t printer_count() = 0;
  // The index'th printer (null past the end), kept alive for as long as the caller holds it.
  virtual SharedPointer<hardware::IPrinter> printer(uint32_t index) = 0;

 protected:
  ~IRedirectedPrinters() = default;
};

// The serial and parallel ports a session may offer the remote computer (RDP's port redirection). Called on the session's thread.
class IRedirectedPorts {
 public:
  virtual uint32_t serial_port_count() = 0;
  // The index'th port (null past the end), kept alive for as long as the caller holds it.
  virtual SharedPointer<hardware::ISerialPort> serial_port(uint32_t index) = 0;
  virtual uint32_t parallel_port_count() = 0;
  virtual SharedPointer<hardware::IParallelPort> parallel_port(uint32_t index) = 0;

 protected:
  ~IRedirectedPorts() = default;
};

// What every session is given; everything must outlive the sessions.
struct SessionEnvironment {
  IServerNetwork* network = nullptr;            // required: how servers are reached
  crypto::IRandom* random = nullptr;            // required: keys, nonces, challenges
  const crypto::TrustStore* roots = nullptr;    // the root certificates a server's certificate is checked against (null: none, so every
                                                // certificate is a question for the user)
  HostTrust* trust = nullptr;                   // the certificates accepted for servers so far (null: every unchecked certificate is asked about)
  uint64_t (*unix_seconds)(void* context) = nullptr;   // the time for certificate validity, and RDP's time zone and NTLM's time (null: none)
  void* clock_context = nullptr;
  // RDP's channels (each null: that channel is not offered).
  audio::AudioMixer* mixer = nullptr;            // where the remote computer's sound plays
  audio::AudioCaptureHub* capture = nullptr;     // the microphone the remote computer may record from
  filesystem::IFileSystem* files = nullptr;      // the system's files, for the folder shared as a drive
  IRedirectedPrinters* printers = nullptr;       // the printers offered to the remote computer
  smartcard::SmartCardManager* smart_cards = nullptr;   // the smart-card readers offered to the remote computer (and for smart-card sign-in)
  IRedirectedPorts* ports = nullptr;             // the serial and parallel ports offered to the remote computer
  IEasyPrintDriver* easy_print = nullptr;        // RDP's Easy Print: the printers are offered for XPS too, rendered here (EasyPrint.hpp)
};

// What a session is started with. Strings are copied by start().
struct SessionSettings {
  StringView host;                     // a name, an IPv4 address or an IPv6 address (with or without brackets)
  uint16_t port = 0;                   // 0: the protocol's default port
  StringView user, domain, password;   // what to sign in with first (empty: asked for if the server wants them)
  uint32_t width = 1024, height = 768; // RDP: the desktop size asked for; VNC: the size asked for with SetDesktopSize where the server can change it (0: keep the server's)
  uint8_t color_depth = 32;            // RDP: 32, 24, 16, 15 or 8 bits per pixel asked of the server; VNC: 32, 16 or 8 (fewer bytes on a slow line)
  bool view_only = false;              // send no input (keys, pointer, clipboard)
  bool shared = true;                  // VNC: leave other viewers connected (ClientInit's shared flag)
  bool clipboard = true;               // exchange clipboard text with the server
  uint32_t keyboard_layout = 0x409;    // RDP: the Windows keyboard layout identifier (0x409: US English)
  StringView client_name;              // RDP: the computer name the server is told (empty: "TheoryCraftOS")
  // RDP's redirection (each needs what SessionEnvironment gives for it):
  bool sound = true;                   // play the remote computer's sound here (the mixer)
  bool microphone = false;             // let the remote computer record from this computer's microphone (the capture hub)
  bool share_desktop = false;          // share the /Desktop folder as a drive, read and write (the files)
  bool printers = true;                // offer this computer's printers (the printers)
  bool smart_cards = true;             // offer this computer's smart-card readers (the smart cards)
  // RDP: run one program of the remote computer as windows of this desktop (RemoteApp, MS-RDPERP: Rdp/RdpRail.hpp) instead of showing its
  // desktop. The model holds the program to start and the windows; it must outlive the session (null: the remote desktop).
  rdp::RemoteApps* remote_apps = nullptr;
  // Where Easy Print's dialogs go (a printer's properties, a document's settings: EasyPrint.hpp); null: none can be shown.
  PrintPrompts* print_prompts = nullptr;
  bool ports = false;                  // offer this computer's serial ports as COMn and parallel ports as LPTn (the ports)
};

// One pointer picture: 0xAARRGGBB pixels, `width` x `height`, with the point that is the pointer's position.
struct RemoteCursor {
  explicit RemoteCursor(allocators::IAllocator& allocator) : pixels(allocator) {}
  List<uint32_t> pixels;
  uint32_t width = 0, height = 0;
  uint32_t hot_x = 0, hot_y = 0;
  bool hidden = false;   // the server wants no pointer drawn
};

// The server's screen as this end knows it: 0xFFRRGGBB pixels (graphics::Format::B8G8R8A8Unorm), `width` x `height`, row after row. Every
// access - decoding into it, painting from it - is made with mutex() held. The drawing functions clip to the framebuffer and record what
// they touched as damage, which the program takes (take_damage()) to know what to paint again.
class RemoteFramebuffer {
 public:
  explicit RemoteFramebuffer(allocators::IAllocator& allocator) : pixels_(allocator) {}
  RemoteFramebuffer(const RemoteFramebuffer&) = delete;
  RemoteFramebuffer& operator=(const RemoteFramebuffer&) = delete;

  kernel::Mutex& mutex() const { return mutex_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  // Goes up with every resize (a new picture: whatever was shown of the old one is gone).
  uint64_t generation() const { return generation_; }
  // The pixels as a surface (valid while the mutex is held and until the next resize).
  graphics::Surface surface();

  // A new size; the contents are black and all of it is damage. False if memory ran out (the size is then 0 x 0). With the mutex held.
  [[nodiscard]] bool resize(uint32_t width, uint32_t height);
  // The pixels `width` wide starting at (x, y), or an empty view if that is not wholly inside.
  ArrayView<uint32_t> span(uint32_t x, uint32_t y, uint32_t width);
  ArrayView<const uint32_t> span(uint32_t x, uint32_t y, uint32_t width) const;
  // The drawing. Each clips to the framebuffer and adds what it drew to the damage.
  void fill(int32_t x, int32_t y, uint32_t width, uint32_t height, uint32_t color);
  // `source` holds `height` rows of `width` pixels, each `pitch` pixels after the last; false (nothing drawn) if it is too short.
  bool put(int32_t x, int32_t y, uint32_t width, uint32_t height, ArrayView<const uint32_t> source, uint32_t pitch);
  // Copies a rectangle within the framebuffer (the two may overlap).
  void copy(int32_t source_x, int32_t source_y, uint32_t width, uint32_t height, int32_t x, int32_t y);
  // Marks a rectangle as changed (for a decoder that wrote through span()).
  void damage(int32_t x, int32_t y, uint32_t width, uint32_t height);
  // What changed since the last call (one rectangle around all of it); false if nothing did.
  bool take_damage(graphics::Rect2D* out);

 private:
  // Clips (x, y, width, height) to the framebuffer; false if nothing is left.
  bool clip(int32_t* x, int32_t* y, uint32_t* width, uint32_t* height) const;

  mutable kernel::Mutex mutex_;
  List<uint32_t> pixels_;
  uint32_t width_ = 0, height_ = 0;
  uint64_t generation_ = 0;
  int32_t damage_left_ = 0, damage_top_ = 0, damage_right_ = 0, damage_bottom_ = 0;   // (right and bottom exclusive; empty when left == right)
};

// Pointer buttons as pointer() takes them.
namespace button {
constexpr uint8_t kLeft = 1 << 0, kMiddle = 1 << 1, kRight = 1 << 2, kBack = 1 << 3, kForward = 1 << 4;
}

// A connection to a remote desktop server. Make one of the protocols' (make_session()), start() it, show framebuffer() and send input.
class RemoteSession {
 public:
  RemoteSession(const RemoteSession&) = delete;
  RemoteSession& operator=(const RemoteSession&) = delete;

  Protocol protocol() const { return protocol_; }

  // Starts the session on a thread of its own. False if it was started before, the settings are not valid (no host) or the thread could
  // not be made (the session is then Disconnected with OutOfMemory).
  [[nodiscard]] bool start(const SessionSettings& settings);
  // Runs the session on the calling thread until it ends (for tests, and for a caller with a thread of its own). False if it was started
  // before or the settings are not valid.
  bool run(const SessionSettings& settings);
  // Ends the session (from any thread); returns at once. The session's thread closes the connection and the state becomes Disconnected
  // with Cancelled, unless it had ended already.
  void disconnect();
  // Waits until the session's thread has finished (after disconnect(), or when the server ended the session). The destructor does this.
  void wait();

  SessionState state() const;
  SessionError error() const;
  // The server's own words about why the session ended (RDP's error info, VNC's failure reason), or what went wrong in more detail; may be
  // empty. False if memory ran out.
  bool copy_detail(String* out) const;
  // The desktop's name (VNC's ClientInit answer) or what the server calls itself; may be empty.
  bool copy_title(String* out) const;
  // What security the connection has, for the status bar ("TLS 1.3, NLA", "VNC authentication, not encrypted").
  bool copy_security(String* out) const;
  // The name and port of the server connected to (as the settings gave them).
  StringView host() const { return host_.view(); }
  uint16_t port() const { return port_; }
  bool view_only() const { return view_only_; }

  RemoteFramebuffer& framebuffer() { return framebuffer_; }
  const RemoteFramebuffer& framebuffer() const { return framebuffer_; }
  // Goes up whenever the pointer picture changes; copy_cursor() gives it (false: the server sent none, draw the normal pointer).
  uint64_t cursor_serial() const;
  bool copy_cursor(RemoteCursor* out) const;
  // Text the server put on its clipboard since the last call (UTF-8). False if there is none new.
  bool take_clipboard(String* out);
  // The server rang its bell since the last call.
  bool take_bell();

  // --- Input (from any thread; queued and sent by the session's thread in order; ignored while not Connected or with view_only)
  // A key (USB HID usage) pressed or released, with the modifier keys held (hardware::modifier bits).
  void key(uint8_t usage, bool pressed, uint8_t modifiers);
  // The pointer at (x, y) in framebuffer pixels with `buttons` (button:: bits) held.
  void pointer(int32_t x, int32_t y, uint8_t buttons);
  // Wheel clicks at (x, y): `vertical` up is positive, `horizontal` right is positive. `buttons` are those held.
  void wheel(int32_t x, int32_t y, uint8_t buttons, int32_t vertical, int32_t horizontal);
  // A character typed some other way than by its key (an input method, Paste as Keystrokes): sent as a Unicode character.
  void type_character(uint32_t codepoint);
  // This end's clipboard has new text (UTF-8): the server is told (if the clipboard is shared).
  void set_clipboard(StringView text);
  // Ctrl+Alt+Del, which this end's own keyboard cannot send (the system takes it).
  void send_ctrl_alt_del();
  // The state of the lock keys, to bring the server's in line with this end's (sent when the session's view gets the focus).
  void sync_locks(bool caps_lock, bool num_lock, bool scroll_lock);
  // Asks the server to change its desktop to this size (VNC's SetDesktopSize where the server allows it); false if the protocol cannot.
  bool request_size(uint32_t width, uint32_t height);
  bool can_resize() const;
  // Asks for the whole picture again.
  void refresh();
  // The view is shown (true) or hidden/minimized (false): RDP's Suppress Output, so a server does not send pictures nobody sees.
  void set_visible(bool visible);

 protected:
  // (Not virtual: the kernel has no operator delete. A session is owned through the UniquePointer make_session() returns, which destroys the
  // protocol's class it was made as; that class's destructor must stop the thread before its members go.)
  ~RemoteSession();
  RemoteSession(allocators::IAllocator& allocator, Protocol protocol, const SessionEnvironment& environment, ISessionHost& host);

  struct InputEvent {
    enum class Kind : uint8_t { Key, Pointer, Wheel, Character, CtrlAltDel, Locks, Resize, Refresh, Visible };
    Kind kind = Kind::Key;
    uint8_t usage = 0, modifiers = 0, buttons = 0;
    bool pressed = false;
    int32_t x = 0, y = 0;
    int32_t vertical = 0, horizontal = 0;
    uint32_t value = 0;   // the codepoint; the lock bits (1 caps, 2 num, 4 scroll); the width (Resize); 1/0 (Visible)
    uint32_t value2 = 0;  // the height (Resize)
  };

  // --- What a protocol implements (on the session's thread)
  // Everything: connects (open_connection()), signs in and runs until the session ends, then returns. Ends the session with finish() or
  // fail() before returning (a return without either is taken as the server ending it normally).
  virtual void protocol_main() = 0;
  // Sends one input event (called between messages and while waiting for the server). False if it could not be sent (the connection is
  // then failed).
  virtual bool send_input(const InputEvent& event) = 0;
  // Tells the server this end's clipboard has new text.
  virtual bool send_clipboard(StringView text) = 0;
  virtual bool protocol_can_resize() const { return false; }
  // Called by the session's thread after it sent the queued input, while it waits for the server: the protocol's timers. False if the
  // session failed.
  virtual bool protocol_poll() { return true; }
  // The longest the session's thread waits for the network before it calls protocol_poll() again (0: a few seconds).
  void set_poll_interval(uint32_t ms) { poll_interval_ms_ = ms; }

  // --- Helpers for the protocols
  allocators::IAllocator& allocator() const { return allocator_; }
  const SessionEnvironment& environment() const { return env_; }
  ISessionHost& session_host() const { return host_iface_; }
  const SessionSettings& settings() const { return settings_; }   // (its strings point at the copies below)
  Credentials& credentials() { return credentials_; }
  uint64_t now_ms() const;
  uint64_t unix_seconds() const { return env_.unix_seconds ? env_.unix_seconds(env_.clock_context) : 0; }

  void set_state(SessionState state);
  // Ends the session with an error (the first one counts) and `detail` (may be empty). Returns false, for `return fail(...)`.
  bool fail(SessionError error, StringView detail = StringView());
  // Ends the session without an error (the server ended it, the user signed out).
  void finish(StringView detail = StringView());
  bool ended() const;
  // What fail() recorded, before the session has really ended: the protocol is going to try again on a new connection (a refused password,
  // a server that wants another security). Closes the connection, forgets the failure and returns true; false (nothing changed) if the
  // session was cancelled meanwhile.
  bool clear_failure();
  SessionError pending_error() const { return error(); }
  bool cancelled() const { return __atomic_load_n(&cancel_, __ATOMIC_ACQUIRE); }
  void set_title(StringView title);
  void set_security(StringView text);
  void notify() { host_iface_.session_changed(); }
  // The server's clipboard has `text` (UTF-8): kept for take_clipboard() and the host told.
  void clipboard_from_server(StringView text);
  void ring_bell();
  // A new pointer picture (copied); `hidden`: none is to be shown. With null pixels the normal pointer is used again.
  void set_cursor(const uint32_t* argb, uint32_t width, uint32_t height, uint32_t hot_x, uint32_t hot_y);
  void hide_cursor();
  void default_cursor();
  // Asks the user (through the host) for credentials of the kind given; false (and the session failed with NoCredentials) if they
  // cancelled. `failed`: the last ones were refused.
  bool ask_credentials(CredentialFields fields, bool failed);
  // Asks the user for a new password to replace an expired one (see ISessionHost::ask_new_password); false (and the session failed with
  // NoCredentials) if they cancelled or the host cannot ask.
  bool ask_new_password(StringView refusal, String* new_password);
  // The input queued for sending: taken one at a time.
  bool next_input(InputEvent* out);
  bool take_outgoing_clipboard(String* out);

  // --- The connection: a byte stream that is TCP, or TLS over it after start_tls().
  // Opens the TCP connection to the settings' server (the state is Connecting). False (and the session failed) if it cannot.
  bool open_connection();
  // Reads exactly `out.size()` bytes. While waiting it sends queued input. `idle`: the server may take as long as it likes to begin (the
  // wait between messages); otherwise a silence of kReadTimeoutMs fails the session. False (with the session failed) on any failure.
  bool read(ByteView out, bool idle = false);
  bool read_u8(uint8_t* out, bool idle = false);
  bool read_be16(uint16_t* out);
  bool read_be32(uint32_t* out);
  bool read_le16(uint16_t* out);
  bool read_le32(uint32_t* out);
  // Reads `count` bytes appended to `out`.
  bool read_append(ByteBuffer* out, uint64_t count);
  bool skip(uint64_t count);
  // Bytes received and not read yet (in this end's buffer or waiting in the socket).
  bool input_waiting() const;
  // Sends all of `data`, waiting for room. False (with the session failed) on failure.
  bool write(ConstByteView data);
  // Sends `data` as far as the connection takes it within half a second, without failing the session and also after disconnect(): the
  // goodbye of a session that is ending (RDP's Disconnect Provider Ultimatum).
  void write_final(ConstByteView data);
  // Runs the TLS handshake over the connection (the state is Securing) and checks the server's identity: its chain against the root
  // certificates for the settings' host name, else the certificate accepted for "<scheme>:<host>:<port>" before, else the user is asked. From
  // then on read() and write() go through TLS. False (and the session failed) if the handshake fails or the identity is not accepted.
  // `configure` may adjust the TLS settings (versions, suites) before the handshake; one that sets TlsConfig::anonymous gets anonymous TLS, whose
  // server has no identity to check (tls()->anonymous() is then true and nothing is asked).
  bool start_tls(StringView scheme, void (*configure)(TlsConfig& config, void* context) = nullptr, void* context = nullptr);
  // After start_tls(): the TLS connection (for the RDP's CredSSP binding to the server's key; null before).
  TlsSocket* tls() const { return tls_.get(); }
  // The server's certificate after start_tls() (DER; empty before).
  ConstByteView server_certificate() const;
  // The connection's network stack, and its peer's address and port (for side connections such as RDP's UDP transport; null / empty
  // before open_connection()).
  INetworkStack* network_stack() const { return stack_; }
  IpAddress peer_address() const { return tcp_ ? tcp_->remote_ip() : IpAddress(); }
  uint16_t peer_port() const { return tcp_ ? tcp_->remote_port() : 0; }
  // The server that open_connection() and start_tls() go to, in place of the settings' (RDP's server redirection); an empty host goes back
  // to the settings' server. False if memory ran out.
  [[nodiscard]] bool set_target(StringView host, uint16_t port);
  StringView target_host() const { return target_host_.empty() ? host_.view() : target_host_.view(); }
  uint16_t target_port() const { return target_port_ ? target_port_ : port_; }
  // A certificate (DER) start_tls() accepts for the next server without asking, as one the roots vouch for: the one a server that was
  // trusted named for the server it sends the session to. Empty: none.
  void pin_certificate(ConstByteView certificate);
  // A server identity that is only a public key (`material` as the server sent it, `fingerprint` the SHA-256 of the key): accepted if it was
  // accepted for "<scheme>:<host>:<port>" before (HostTrust, or earlier in this session), else put to the user. False (and the session
  // failed with IdentityRejected) if it is not accepted.
  bool confirm_server_key(StringView scheme, ConstByteView material, const uint8_t fingerprint[32]);
  // While on, the states a new connection passes through (Connecting to Starting) are shown as Reconnecting.
  void set_reconnecting(bool on);
  // Waits `ms` milliseconds; false (at once) if the session is cancelled meanwhile.
  bool pause_ms(uint32_t ms);
  // Closes the connection (at the end of the session).
  void close_connection();
  // Sends what the program queued, as the protocol's send_input() / send_clipboard() (also called by read() while it waits).
  bool pump_input();

  static constexpr uint32_t kReadTimeoutMs = 60000, kWriteTimeoutMs = 60000, kConnectTimeoutMs = 20000, kTlsTimeoutMs = 30000;
  static constexpr uint32_t kMaxQueuedInput = 4096;

 private:
  static void thread_main(void* self);
  // The identity question with what is known about the server: true if it is accepted (by HostTrust, earlier in this session or the user).
  bool confirm_identity(StringView scheme, IdentityQuestion& question);
  bool copy_settings(const SessionSettings& settings);
  void enqueue(const InputEvent& event);
  // Fills the receive buffer with what the connection has (at least one byte): waits, sending input, as read() says.
  bool refill(bool idle, uint64_t* last_activity);
  // Waits a moment for the network to do something.
  void wait_for_network();

  allocators::IAllocator& allocator_;
  const Protocol protocol_;
  SessionEnvironment env_;
  ISessionHost& host_iface_;
  SessionSettings settings_;
  String host_, user_, domain_, password_, client_name_;
  String target_host_;
  uint16_t target_port_ = 0;
  uint8_t pinned_[32] = {};
  bool has_pin_ = false;
  bool reconnecting_ = false;
  struct Accepted {
    explicit Accepted(allocators::IAllocator& allocator) : key(allocator) {}
    String key;
    uint8_t fingerprint[32] = {};
  };
  List<Accepted> accepted_;          // the identities the user accepted in this session (asked once, also without a HostTrust)
  Credentials credentials_;
  uint16_t port_ = 0;
  bool view_only_ = false;

  RemoteFramebuffer framebuffer_;

  // (mutex_) state, texts, cursor, clipboard, the queued input
  mutable kernel::Mutex mutex_;
  SessionState state_ = SessionState::Idle;
  SessionError error_ = SessionError::None;
  bool ended_ = false;
  String detail_, title_, security_;
  RemoteCursor cursor_;
  bool has_cursor_ = false;
  uint64_t cursor_serial_ = 0;
  String clipboard_in_, clipboard_out_;
  bool clipboard_in_new_ = false, clipboard_out_new_ = false, bell_ = false;
  List<InputEvent> input_;
  uint64_t input_head_ = 0;          // input_[input_head_..] are waiting

  bool started_ = false;
  bool cancel_ = false;              // (atomic)
  kernel::Thread* thread_ = nullptr;

  // the connection (the session's thread only)
  INetworkStack* stack_ = nullptr;
  SharedPointer<ITcpSocket> tcp_;
  UniquePointer<TlsSocket> tls_;
  ITcpSocket* io_ = nullptr;         // tls_ once there is one, else tcp_
  uint8_t rx_[16384];
  uint32_t rx_start_ = 0, rx_end_ = 0;
  bool pumping_ = false;             // (no input is sent from inside send_input())
  uint32_t poll_interval_ms_ = 0;
};

// A session of the protocol (RDP or VNC). Null if memory ran out.
UniquePointer<RemoteSession> make_session(allocators::IAllocator& allocator, Protocol protocol, const SessionEnvironment& environment, ISessionHost& host);

}  // namespace network::remote
