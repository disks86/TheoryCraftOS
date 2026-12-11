# Remote Desktop

Remote Desktop shows the screen of another computer in a window and works it with this computer's keyboard and mouse. It speaks two
protocols:

- **RDP**, the Remote Desktop Protocol of Windows (MS-RDPBCGR), to Windows computers and to servers such as xrdp and FreeRDP's.
- **VNC** (RFB, RFC 6143), to VNC servers of every kind: TigerVNC, TightVNC, RealVNC, x11vnc, QEMU's and macOS's Screen Sharing.

Start it from the Start menu (**Remote Desktop**). Pick the protocol, type the computer (`host`, `host:port` or `[IPv6 address]:port`) and
optionally a user name, and choose **Connect** (or press `Enter`). The window asks for a password when the computer wants one, and asks
before trusting a certificate it cannot check.

## The pieces

| Where | What |
| --- | --- |
| `src/Network/RemoteDesktop/RemoteSession.hpp` | The session every protocol shares: the connection on a thread of its own, the framebuffer, the pointer, the input queue, the clipboard, TLS with certificate checks, and the questions to the user (`ISessionHost`). |
| `src/Network/RemoteDesktop/RemoteKeys.hpp` | USB HID usages to PC scancodes (RDP), QEMU key codes and X keysyms (VNC). |
| `src/Network/RemoteDesktop/Rdp/` | The RDP client: `RdpSession` (the connection sequence, updates, input, the clipboard channel), `CredSsp` (Network Level Authentication with NTLM), `RdpSecurity` (Standard RDP Security: the server's key, the session keys, RC4 and FIPS encryption, the MACs), `RdpRedirection` (server redirection and RDSTLS), `RdpAutoReconnect` (the logon notifications and the auto-reconnect cookie), `RdpLicensing` (MS-RDPELE), `RdpCodecs` (interleaved RLE, planar, pointers). |
| `src/Network/RemoteDesktop/Vnc/` | The VNC client: `VncSession` and its decoders. |
| `src/Desktop/RemoteDesktop.hpp` | The window: the connection row, the remote screen (`RemoteScreenView`), menus, the status bar and the dialogs. |

New protocols plug in by deriving from `RemoteSession` (implementing `protocol_main()`, `send_input()` and `send_clipboard()`) and adding
a case to `make_session()`.

## RDP

- **Security**: TLS (1.2 or 1.3) and Network Level Authentication (CredSSP versions 2 to 6 with NTLMv2, the MIC, sealing and the binding
  of the TLS key), including the early user authorization result of `HYBRID_EX`. A refused password is asked for again and the connection
  made anew. TLS and NLA are always preferred; Standard RDP Security is used only when the server picks it.
- **Standard RDP Security** (MS-RDPBCGR 5.3), for a server that allows nothing else: one that sends no negotiation response (RDP 4 and
  5), one that refuses TLS with `SSL_NOT_ALLOWED_BY_SERVER` (the client connects again offering Standard RDP Security alone), or one that
  picks `PROTOCOL_RDP`. All four methods are offered: RC4 with 40, 56 and 128-bit keys (the MAC, the salted MAC once both ends say so in
  their capabilities, a key update every 4096 packets each way) and FIPS (Triple DES in CBC mode with HMAC-SHA-1, padded to whole blocks).
  The server's key comes from its proprietary certificate or the last certificate of its X.509 chain; the client random goes back under
  it (the Security Exchange PDU). Every slow-path PDU on every channel, the fast path both ways, the Client Info PDU, the virtual channels
  and, when the server says it takes them so, the licensing PDUs are encrypted and signed; a PDU whose MAC does not match ends the session.
  Encryption level low (only the client's PDUs encrypted) and method none (nothing encrypted) work as the server asks. Nothing vouches for
  the server's key, so it is put to the user like an unknown certificate, by the SHA-256 of the key, and remembered with `HostTrust` under
  `rdp-rsa:<host>:<port>`, apart from the server's TLS certificate. The status bar names it: "Standard RDP Security (RC4 128-bit)".
- **Server redirection** (2.2.13), both the standard-security and the enhanced-security PDU: the session is connected again to the
  target, trying its address, its other addresses, its fully qualified name, its NetBIOS name and then the same server, with the load
  balance information as the routing token of the X.224 Connection Request, the session's identifier in the cluster data
  (`REDIRECTED_SESSIONID_FIELD_VALID`), and the user name, domain and password the broker gave (a password that is a cookie goes back in
  the Client Info PDU as it came). A password encrypted for the target (`LB_PASSWORD_IS_PK_ENCRYPTED`) is sent with the redirection GUID
  over RDSTLS. The target's certificate in the packet (`LB_TARGET_CERTIFICATE`) is accepted without a question when the broker's own
  identity was checked by TLS. `LB_NOREDIRECT` keeps the information for later connections; a TsvUrl that is not the one this end sent
  ends the session; `LB_SMARTCARD_LOGON` is refused with the reason. Five redirections in a row without a session in between are a loop.
- **Automatic reconnection** (5.5): the auto-reconnect cookie of the Save Session Info PDU is kept, with the session's identifier from
  the logon notifications. When the connection breaks (not when the user disconnects, nor when the server ends the session with error info
  or a Disconnect Provider Ultimatum) it is made again up to five times, after pauses of 0, 1, 2, 4 and 8 seconds, the status bar saying
  "Reconnecting..."; the Client Info PDU carries the cookie's answer (HMAC-MD5 of the connection's client random, zeros with TLS). An
  Auto-Reconnect Status PDU drops the cookie and the server's usual sign-in follows.
- **Certificates** are checked against the system's root certificates and the computer's name or address. A certificate they do not vouch
  for (most Remote Desktop servers have a self-signed one) is asked about, showing its SHA-256 fingerprint; an accepted one is remembered
  (`network::HostTrust`) and asked about again only if it changes.
- **Connection**: X.224 negotiation, MCS and GCC, the Client Info PDU (with automatic sign-in when a password was given), licensing (the
  usual "valid client" answer, and the whole exchange for a server with a licence server: the premaster secret under the server's RSA key
  from its proprietary or X.509 certificate, the platform challenge, the licence checked by its MAC), the capability exchange and the
  finalization, and Deactivate All followed by a new Demand Active (a server that changes its desktop size).
- **Pictures**: bitmap updates over the fast path and the slow path, uncompressed and compressed (interleaved RLE at 8, 15, 16 and 24 bits
  per pixel, planar at 32), fragmented fast-path updates, palettes; pointers (colour, new, large, cached, the system's, hidden).
- **Input**: scancodes (Pause as its `E1` sequence), the mouse with the wheel both ways and the back and forward buttons, Unicode
  characters, the lock keys, Ctrl+Alt+Del; over the fast path when the server offers it. Refresh Rect and Suppress Output.
- **Clipboard**: text both ways over the `cliprdr` channel (MS-RDPECLIP), Unicode, with Windows line ends converted.
- **Ending**: the server's error info is shown in the status bar ("Another user connected to the session."); signing out or disconnecting
  on the remote computer ends the session normally.

## VNC

- **Versions** 3.3, 3.7 and 3.8 (and the variants servers announce).
- **Security**: none, VNC authentication, and VeNCrypt with X.509 TLS (X509None, X509Vnc, X509Plain) and Plain.
- **Encodings**: Raw, CopyRect, RRE, Hextile, Zlib, ZRLE and Tight (with JPEG), the cursor, desktop size and extended desktop size
  pseudo-encodings (resizing the remote desktop where the server allows it), LastRect, QEMU's extended key events and LED state.
- **Clipboard**: Latin-1 text both ways (what the core protocol carries).

## Keyboard

While the remote screen has the keyboard focus every key goes to the remote computer, presses and releases, including `Tab`, `Esc`, the
Windows key and the modifier keys themselves. The desktop's own shortcuts still work. `Ctrl+Alt+Home` (**Keyboard > Release Keyboard**)
gives the keyboard back to this computer; clicking the screen or **View > Remote Screen** sends it there again. `Ctrl+Alt+Del` cannot be
typed (this computer takes it), so it is on the Keyboard menu. Keys held down when the focus leaves the screen are released on the remote
computer.

## Open gaps

These are not done yet; each fails cleanly with the reason in the status bar instead of half-working:

- RDP: drawing orders, RemoteFX/GFX surface commands and bulk compression are not offered (the server then sends bitmaps, which every
  server supports); dynamic virtual channels (so no resizing of the remote desktop while connected, no audio, no drive or printer
  redirection); smart-card sign-in (also when a redirection asks for it: there is no smart-card reader layer) and Kerberos sign-in.
- VNC: the anonymous-Diffie-Hellman VeNCrypt types (TLSNone, TLSVnc, TLSPlain), which need cipher suites the TLS stack does not have; the
  back and forward mouse buttons (the core protocol has no bits for them); the lock keys are brought in line only with QEMU's LED extension.
- The window shows the remote screen at its actual size with scroll bars; there is no scaling to the window yet. The lock-key state of
  this keyboard is not known to the toolkit, so it is not sent when the screen gets the focus.
- The RDP client was checked against a server written from the specifications in the host tests (`tests/RdpTest.cpp`), not against a
  Windows or FreeRDP server: none was available where it was written.

## Tests

- `tests/RdpTest.cpp`: the RDP client against a server written from the specifications, from negotiation to sign-out, with NLA, full
  licensing, the clipboard and every kind of input; then every server message cut short or damaged. Standard RDP Security with a server
  side written from the specification (not with `RdpSecurity`): the client random decrypted with the server's private key, every MAC
  checked, the key updates after more than 4096 packets each way, each method and level, the proprietary certificate and the X.509 chain,
  licensing encrypted and not; server redirection in both forms (unreachable first address, routing token, cluster data, credentials,
  the pinned certificate, RDSTLS, `LB_NOREDIRECT`, the TsvUrl, the loop limit, smart cards); automatic reconnection (TLS and Standard RDP
  Security, a failed attempt, the Auto-Reconnect Status PDU, no reconnection after a sign-out, every attempt failing); the new parsers
  truncated and with bits flipped.
- `tests/CredSspTest.cpp`, `tests/CredSspTestServer.hpp`: NTLM sealing against MS-NLMP 4.2.4's vectors and CredSSP against a server that
  checks what Windows checks.
- `tests/RdpCodecsTest.cpp`: the bitmap and pointer decoders against reference encoders.
- `tests/VncTest.cpp`: the VNC client against a fake RFB server, every security type and encoding, and damaged messages.
- `tests/RemoteDesktopTest.cpp`: the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test as a user does: the
  connection row, the password question, the picture, keys, the mouse, the clipboard both ways, Ctrl+Alt+Del, Release Keyboard,
  disconnecting, and the messages when something goes wrong.
- `tests/vnc_live.sh` (with `tests/RemoteLive.cpp`): the VNC client against QEMU's VNC server.

Run them with `tests/run_host_tests.sh RdpTest CredSspTest RdpCodecsTest VncTest RemoteDesktopTest`.
