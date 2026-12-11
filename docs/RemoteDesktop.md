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
| `src/Network/RemoteDesktop/Rdp/` | The RDP client: `RdpSession` (the connection sequence, updates, input, the clipboard channel), `CredSsp` (Network Level Authentication with NTLM), `RdpLicensing` (MS-RDPELE), `RdpCodecs` (interleaved RLE, planar, pointers), `RdpBulk` (bulk decompression), `RdpSurfaceCommands` (surface commands), `RdpRfx` (RemoteFX, with the tile decode as free functions for a later RemoteFX Progressive / GFX decoder), `RdpNsc` (NSCodec). |
| `src/Network/RemoteDesktop/Vnc/` | The VNC client: `VncSession` and its decoders. |
| `src/Desktop/RemoteDesktop.hpp` | The window: the connection row, the remote screen (`RemoteScreenView`), menus, the status bar and the dialogs. |

New protocols plug in by deriving from `RemoteSession` (implementing `protocol_main()`, `send_input()` and `send_clipboard()`) and adding
a case to `make_session()`.

## RDP

- **Security**: TLS (1.2 or 1.3) and Network Level Authentication (CredSSP versions 2 to 6 with NTLMv2, the MIC, sealing and the binding
  of the TLS key), including the early user authorization result of `HYBRID_EX`. A refused password is asked for again and the connection
  made anew. Standard RDP Security (the old RC4 encryption without TLS) is not supported: such a server is told so, with how to turn on
  TLS.
- **Certificates** are checked against the system's root certificates and the computer's name or address. A certificate they do not vouch
  for (most Remote Desktop servers have a self-signed one) is asked about, showing its SHA-256 fingerprint; an accepted one is remembered
  (`network::HostTrust`) and asked about again only if it changes.
- **Connection**: X.224 negotiation, MCS and GCC, the Client Info PDU (with automatic sign-in when a password was given), licensing (the
  usual "valid client" answer, and the whole exchange for a server with a licence server: the premaster secret under the server's RSA key
  from its proprietary or X.509 certificate, the platform challenge, the licence checked by its MAC), the capability exchange and the
  finalization, and Deactivate All followed by a new Demand Active (a server that changes its desktop size).
- **Pictures**: bitmap updates over the fast path and the slow path, uncompressed and compressed (interleaved RLE at 8, 15, 16 and 24 bits
  per pixel, planar at 32), fragmented fast-path updates, palettes; pointers (colour, new, large, cached, the system's, hidden).
  Surface commands (Set Surface Bits, Stream Surface Bits, Frame Marker) with the codecs of the Bitmap Codecs capability: RemoteFX
  (MS-RDPRFX: RLGR1 and RLGR3, dequantization, the three-level inverse wavelet transform, YCbCr to RGB, regions and tilesets, image and video
  mode), NSCodec (MS-RDPNSC: run-length planes, colour loss, chroma subsampling, YCoCg) and uncompressed pictures. The uncompressed and
  NSCodec pictures of a surface command are bottom-up, as Windows' and FreeRDP's clients take them.
- **Bulk compression** (MS-RDPBCGR 3.1.8): the client offers RDP 6.1 and takes whatever type the server sends, RDP 4.0 (8 KB MPPC), 5.0
  (64 KB MPPC), 6.0 (NCRUSH) and 6.1 (XCRUSH, with its level-2 RDP 5.0 pass), on slow-path share data PDUs, fast-path updates (each fragment
  on its own) and static virtual channel chunks (`VCCAPS_COMPR_SC`). The updates (slow and fast path together) share one context; the
  static virtual channels share a second one, kept apart from the updates' (the specification does not say whether each channel has its
  own; Windows compresses channel data with RDP 5.0 in one context for the connection).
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

- RDP: Standard RDP Security; drawing orders (MS-RDPEGDI primary, secondary and alternate secondary orders, the glyph, brush, offscreen and
  revision 2 bitmap caches, and so the Persistent Key List PDU) are not offered: the Order capability's support array is all zero, so the
  server draws with bitmap updates and surface commands instead; the graphics pipeline (MS-RDPEGFX, which needs dynamic virtual
  channels) and RemoteFX Progressive are not offered; the Frame Acknowledge capability is not offered (frame markers are taken and
  need no acknowledgement); dynamic virtual channels (so no resizing of the remote desktop while connected, no audio, no drive
  or printer redirection); server redirection (load-balanced farms); auto-reconnect cookies; smart-card and Kerberos sign-in.
- VNC: the anonymous-Diffie-Hellman VeNCrypt types (TLSNone, TLSVnc, TLSPlain), which need cipher suites the TLS stack does not have; the
  back and forward mouse buttons (the core protocol has no bits for them); the lock keys are brought in line only with QEMU's LED extension.
- The window shows the remote screen at its actual size with scroll bars; there is no scaling to the window yet. The lock-key state of
  this keyboard is not known to the toolkit, so it is not sent when the screen gets the focus.
- The RDP client was checked against a server written from the specifications in the host tests (`tests/RdpTest.cpp`), not against a
  Windows or FreeRDP server: none was available where it was written.

## Tests

- `tests/RdpTest.cpp`: the RDP client against a server written from the specifications, from negotiation to sign-out, with NLA, full
  licensing, the clipboard and every kind of input; then every server message cut short or damaged.
- `tests/CredSspTest.cpp`, `tests/CredSspTestServer.hpp`: NTLM sealing against MS-NLMP 4.2.4's vectors and CredSSP against a server that
  checks what Windows checks.
- `tests/RdpCodecsTest.cpp`: the bitmap and pointer decoders against reference encoders.
- `tests/RdpBulkTest.cpp` (with the reference compressors of `tests/RdpBulkReference.hpp`): the RDP 6.0 tables as a complete prefix code,
  the RDP 6.0 walkthrough example, a hand-made RDP 4.0 packet, streams of every type through the decompressor (AT_FRONT and FLUSHED
  included), then cut short and with bits flipped.
- `tests/RdpRfxTest.cpp` (with the reference encoders of `tests/RdpRfxReference.hpp`): RLGR1 and RLGR3 exactly, the wavelet transform and
  whole tiles within a tolerance, RemoteFX message streams with clipping regions in image and video mode, NSCodec's run-length coding and
  pictures at every colour loss level with and without subsampling, and damaged streams.
- `tests/RdpTest.cpp` also runs the whole session with each bulk compression type (the updates and the clipboard channel compressed) and
  checks the pictures of RemoteFX, NSCodec and uncompressed surface commands; its damage runs cover compressed messages.
- `tests/VncTest.cpp`: the VNC client against a fake RFB server, every security type and encoding, and damaged messages.
- `tests/RemoteDesktopTest.cpp`: the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test as a user does: the
  connection row, the password question, the picture, keys, the mouse, the clipboard both ways, Ctrl+Alt+Del, Release Keyboard,
  disconnecting, and the messages when something goes wrong.
- `tests/vnc_live.sh` (with `tests/RemoteLive.cpp`): the VNC client against QEMU's VNC server.

Run them with `tests/run_host_tests.sh RdpTest CredSspTest RdpCodecsTest RdpBulkTest RdpRfxTest VncTest RemoteDesktopTest`.
