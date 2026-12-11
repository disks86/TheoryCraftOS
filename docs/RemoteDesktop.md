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
| `src/Network/RemoteDesktop/Rdp/` | The RDP client: `RdpSession` (the connection sequence, updates, input, the clipboard channel), `CredSsp` (Network Level Authentication with NTLM), `RdpLicensing` (MS-RDPELE), `RdpCodecs` (interleaved RLE, planar, pointers). |
| `src/Network/RemoteDesktop/Vnc/` | The VNC client: `VncSession` and its decoders. |
| `src/Desktop/RemoteDesktop.hpp` | The window: the connection row, the remote screen (`RemoteScreenView`), menus, the status bar and the dialogs. |
| `src/Desktop/RemoteScreenScaler.hpp` | Scale to Window: area averaging when smaller, bilinear when larger, rescaling only what changed; the mapping of the mouse back. |
| `src/Desktop/RemoteDesktopSettings.hpp` | The settings file, `/AppStore/RemoteDesktop/settings.txt`: the recent connections and the view. |

## Viewing

**View > Actual Size** (`Ctrl+Alt+Page Up`) shows the remote screen pixel for pixel, with scroll bars when it is larger than the window.
**View > Scale to Window** (`Ctrl+Alt+Page Down`) fits it to the window with its shape kept, centred, the rest in the theme's backdrop; no
scroll bars. Smaller is area averaging, larger is bilinear filtering, and only the part of the picture a remote update reached is scaled
again. A click maps back to the remote pixel shown under the pointer; clicks and the wheel in the bars beside the picture go nowhere. When
the remote desktop changes size the picture takes the new shape. The choice is remembered.

## Recent connections

After a connection is made, its protocol, computer and user name (never a password) go to the top of the list on the **File** menu,
numbered `1` to `9` and `0` as their access keys, at most ten. Choosing one fills in the connection row and connects. **File > Clear
Recent Connections** asks first (Cancel is the default) and empties the list. The list is kept in `/AppStore/RemoteDesktop/settings.txt`
(a text file: a header line, then `view` and `recent` lines of tab-separated fields; damaged lines are left out, and the file is written
to `settings.txt.new` and renamed, so a save cut short leaves the old or the new list).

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
computer. `Ctrl+Alt+Page Up` and `Ctrl+Alt+Page Down` (Actual Size, Scale to Window) also work while the screen has the keyboard, and are
not sent.

When the screen gets the keyboard, and when a connection is made while it has it, the remote computer's Caps Lock, Num Lock and Scroll
Lock are brought in line with this keyboard's (RDP's synchronize event; VNC through QEMU's LED state, see below). The keyboard drivers
keep the lock state (`IKeyboard::locks()`), light the LEDs (PS/2 `0xED`, USB HID output report) and share it among all keyboards; the
toolkit has it as `Window::lock_keys()`, `caps_lock()`, `num_lock()` and `scroll_lock()`.

## Open gaps

These are not done yet; each fails cleanly with the reason in the status bar instead of half-working:

- RDP: Standard RDP Security; drawing orders, RemoteFX/GFX surface commands and bulk compression are not offered (the server then sends
  bitmaps, which every server supports); dynamic virtual channels (so no resizing of the remote desktop while connected, no audio, no drive
  or printer redirection); server redirection (load-balanced farms); auto-reconnect cookies; smart-card and Kerberos sign-in.
- VNC: the anonymous-Diffie-Hellman VeNCrypt types (TLSNone, TLSVnc, TLSPlain), which need cipher suites the TLS stack does not have; the
  back and forward mouse buttons (the core protocol has no bits for them); the lock keys are brought in line only with QEMU's LED extension.
- The virtio and Bluetooth keyboards keep the lock state but do not light their LEDs: neither driver has an output path for them yet.
- The RDP client was checked against a server written from the specifications in the host tests (`tests/RdpTest.cpp`), not against a
  Windows or FreeRDP server: none was available where it was written.

## Tests

- `tests/RdpTest.cpp`: the RDP client against a server written from the specifications, from negotiation to sign-out, with NLA, full
  licensing, the clipboard and every kind of input; then every server message cut short or damaged.
- `tests/CredSspTest.cpp`, `tests/CredSspTestServer.hpp`: NTLM sealing against MS-NLMP 4.2.4's vectors and CredSSP against a server that
  checks what Windows checks.
- `tests/RdpCodecsTest.cpp`: the bitmap and pointer decoders against reference encoders.
- `tests/VncTest.cpp`: the VNC client against a fake RFB server, every security type and encoding, and damaged messages.
- `tests/RemoteDesktopTest.cpp`: the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test as a user does: the
  connection row, the password question, the picture, keys, the mouse, the clipboard both ways, Ctrl+Alt+Del, Release Keyboard,
  disconnecting, and the messages when something goes wrong; Scale to Window (the picture, the letterbox, the mouse mapped back, a remote
  resize), the recent connections (saved, chosen by the keyboard, cleared after the question), the lock keys sent on focus; and the
  settings file cut short and bit-flipped.
- `tests/GuiTest.cpp`: the scaler's values and partial rescaling, the lock-key state of the drivers, the composite keyboard and the
  window, and digit access keys in menus.
- `tests/vnc_live.sh` (with `tests/RemoteLive.cpp`): the VNC client against QEMU's VNC server.

Run them with `tests/run_host_tests.sh RdpTest CredSspTest RdpCodecsTest VncTest RemoteDesktopTest GuiTest`.
