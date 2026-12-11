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
- **Drawing orders** (MS-RDPEGDI, `Rdp/RdpOrders.*`), over the fast path and the slow path, with the whole field encoding (field flags, zero
  field bytes, coordinate deltas, bounds and their deltas, DELTA_RECTS and DELTA_PTS):
  - primary: DstBlt, PatBlt, ScrBlt, MemBlt, Mem3Blt, their Multi forms, OpaqueRect and MultiOpaqueRect, LineTo, Polyline, PolygonSC and
    PolygonCB, EllipseSC and EllipseCB, SaveBitmap, GlyphIndex, FastIndex and FastGlyph (DrawNineGrid and MultiDrawNineGrid are not offered);
  - secondary: Cache Bitmap revisions 1, 2 and 3 (uncompressed, interleaved, planar, and NSCodec and RemoteFX in revision 3), Cache Color
    Table, Cache Glyph revisions 1 and 2, Cache Brush (1 bit per pixel and colour, compressed or not);
  - alternate secondary: Create Offscreen Bitmap, Switch Surface and Frame Marker (Stream Bitmap and GDI+ are not offered).
  The caches offered: three revision 2 bitmap caches (not persistent, so the Persistent Key List sent is empty) when the server's Bitmap
  Cache Host Support asks for them, else revision 1; ten glyph caches and the fragment cache (`GLYPH_SUPPORT_ENCODE`); 500 offscreen bitmaps
  in 7680 KB; 256 brushes of each kind (`BRUSH_COLOR_FULL`); six colour tables.
  The rasterizer (`Rdp/RdpGdi.*`) has all 256 ROP3 codes (the common ones specialised), lines with the ROP2 codes drawn as Windows' Bresenham
  draws them, polygons in alternate and winding fill, ellipses, glyphs, palette translation at 8 bits per pixel, offscreen bitmaps as
  targets, every write clipped, and the damage reported to the screen.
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
- **Security**: none, VNC authentication, VeNCrypt with X.509 TLS (X509None, X509Vnc, X509Plain), with anonymous TLS (TLSNone, TLSVnc,
  TLSPlain) and Plain, and the old anonymous "TLS" type 18 of Vino and gtk-vnc (TLS first, then None or VNC authentication inside it). The
  order of preference is X.509, then anonymous TLS, then the unencrypted types; VeNCrypt Plain only when the server has nothing else.
- **Anonymous TLS** is TLS 1.2 with anonymous Diffie-Hellman (`TlsConfig::anonymous`, offered only when a protocol asks for it): the suites
  GnuTLS's `ANON-DH` and `ANON-ECDH` negotiate (`TLS_DH_anon_WITH_AES_128/256_GCM_SHA256/384`, `..._AES_128/256_CBC_SHA256`,
  `..._AES_128/256_CBC_SHA`, `TLS_ECDH_anon_WITH_AES_128/256_CBC_SHA` over X25519, P-256 and P-384), with the extended master secret and
  encrypt-then-MAC. The server's group is checked: an odd prime of 1024 to 8192 bits (libvncserver and Vino use 1024), a generator and a public
  value strictly between 1 and p - 1, and the shared secret too. Nothing proves who the server is, so the status bar says so:
  "Anonymous TLS 1.2 (identity not verified), VeNCrypt TLSVnc"; no certificate question is asked.
- **Encodings**: Raw, CopyRect, RRE, Hextile, Zlib, ZRLE and Tight (with JPEG), the cursor, desktop size and extended desktop size
  pseudo-encodings (resizing the remote desktop where the server allows it), LastRect, QEMU's extended key events and LED state.
- **Mouse**: the back and forward buttons with the ExtendedMouseButtons pseudo-encoding (-316): once the server has answered with its empty
  rectangle, a PointerEvent with bit 7 of the mask set and a second mask byte (bit 0 back, bit 1 forward); before that, or with a server
  that does not have it, they are not sent (bit 7 stays 0, as rfbproto asks).
- **Clipboard**: UTF-8 text both ways with the Extended Clipboard pseudo-encoding (0xC0A1E5CE, TigerVNC, RealVNC, x11vnc, QEMU): this end
  answers the server's caps with text only (up to 16 MiB unasked), asks for the text when the server notifies it, takes Provide messages in
  either zlib style (TigerVNC's sync-flushed stream, libvncserver's whole one), answers Request (with a Provide of no format for formats it
  does not have) and Peek, and sends its own text as a Provide when the server takes it at that size, else as a Notify. CR LF and the NUL
  are converted. Servers without the extension (or whose caps have no text) get Latin-1 text, which is all the core protocol carries.
- **Lock keys**: with QEMU's LED state the viewer's Caps, Num and Scroll Lock are brought in line when the screen gets the focus (the keys
  are pressed where they differ); other servers do not say what their locks are, so nothing is pressed there.

## Keyboard

While the remote screen has the keyboard focus every key goes to the remote computer, presses and releases, including `Tab`, `Esc`, the
Windows key and the modifier keys themselves. The desktop's own shortcuts still work. `Ctrl+Alt+Home` (**Keyboard > Release Keyboard**)
gives the keyboard back to this computer; clicking the screen or **View > Remote Screen** sends it there again. `Ctrl+Alt+Del` cannot be
typed (this computer takes it), so it is on the Keyboard menu. Keys held down when the focus leaves the screen are released on the remote
computer.

## Open gaps

These are not done yet; each fails cleanly with the reason in the status bar instead of half-working:

- RDP: Standard RDP Security; the persistent bitmap cache (bitmaps kept on disk between sessions: the revision 2 caches are offered without
  it, and the Persistent Key List is empty); the DrawNineGrid, MultiDrawNineGrid, Stream Bitmap and GDI+ orders (not offered, so servers
  draw those with other orders); the graphics pipeline (MS-RDPEGFX, which needs dynamic virtual
  channels) and RemoteFX Progressive are not offered; the Frame Acknowledge capability is not offered (frame markers are taken and
  need no acknowledgement); dynamic virtual channels (so no resizing of the remote desktop while connected, no audio, no drive
  or printer redirection); server redirection (load-balanced farms); auto-reconnect cookies; smart-card and Kerberos sign-in.
- VNC: the lock keys are brought in line only with QEMU's LED extension (no other server says what its locks are); the back and forward
  buttons only reach servers with the ExtendedMouseButtons extension; TigerVNC's Fence and ContinuousUpdates extensions are not offered (the
  viewer asks for each update, which every server supports); the Extended Clipboard carries text only (RTF, HTML and pictures are declined).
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
- `tests/RdpOrdersTest.cpp`: the drawing orders through a reference encoder written from MS-RDPEGDI (every primary order, field deltas,
  zero field bytes, bounds with deltas, DELTA_RECTS and DELTA_PTS, the secondary and alternate secondary orders), drawn and compared pixel by
  pixel with reference rasterizers: all 256 ROP3 codes from their truth tables, lines against Windows' Bresenham in closed form, polygons
  and ellipses by testing every pixel centre, glyphs bit by bit; the bitmap (revisions 1, 2 and 3), colour table, brush, glyph, fragment and
  offscreen caches, 8- and 16-bit sessions; then every order cut short (each prefix must fail) and with bits flipped.
- `tests/RdpBulkTest.cpp` (with the reference compressors of `tests/RdpBulkReference.hpp`): the RDP 6.0 tables as a complete prefix code,
  the RDP 6.0 walkthrough example, a hand-made RDP 4.0 packet, streams of every type through the decompressor (AT_FRONT and FLUSHED
  included), then cut short and with bits flipped.
- `tests/RdpRfxTest.cpp` (with the reference encoders of `tests/RdpRfxReference.hpp`): RLGR1 and RLGR3 exactly, the wavelet transform and
  whole tiles within a tolerance, RemoteFX message streams with clipping regions in image and video mode, NSCodec's run-length coding and
  pictures at every colour loss level with and without subsampling, and damaged streams.
- `tests/RdpTest.cpp` also runs the whole session with each bulk compression type (the updates and the clipboard channel compressed) and
  checks the pictures of RemoteFX, NSCodec and uncompressed surface commands and of drawing orders over both paths (with the Confirm
  Active's order, cache, glyph, brush and offscreen sets and the empty Persistent Key List checked); its damage runs cover compressed
  messages.
- `tests/VncTest.cpp`: the VNC client against a fake RFB server, every security type and encoding, and damaged messages. Anonymous TLS
  against `tests/VncAnonTlsServer.hpp`, a TLS 1.2 DH_anon/ECDH_anon server written from RFC 5246 and RFC 4492: every anonymous suite, groups
  of 1024 and 2048 bits, the type 18 handshake, and the groups, public values and messages that must be refused (small, huge or even primes,
  0, 1, p - 1 and p as the public value, a generator of 1, a certificate request, a wrong Finished, every truncation and many bit flips of the
  key exchange), and that a certificate connection never offers or takes an anonymous suite. The extended mouse buttons, the Extended
  Clipboard both ways (caps, notify, request, peek, provide in both zlib styles) with truncated and damaged messages.
- `tests/RemoteDesktopTest.cpp`: the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test as a user does: the
  connection row, the password question, the picture, keys, the mouse, the clipboard both ways, Ctrl+Alt+Del, Release Keyboard,
  disconnecting, and the messages when something goes wrong.
- `tests/vnc_live.sh` (with `tests/RemoteLive.cpp`): the VNC client against QEMU's VNC server, including VeNCrypt TLSNone and TLSVnc over
  QEMU's GnuTLS anonymous credentials (groups of 2048 and 1024 bits) and its Extended Clipboard caps.

Run them with `tests/run_host_tests.sh RdpTest CredSspTest RdpCodecsTest RdpBulkTest RdpRfxTest RdpOrdersTest VncTest RemoteDesktopTest`.
