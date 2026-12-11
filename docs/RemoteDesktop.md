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
- **Dynamic virtual channels** (MS-RDPEDYC, `Rdp/RdpDynamicChannels.*`) over `drdynvc`: capabilities versions 1 to 3, channels opened by
  name for a listener (`IDynamicChannelListener`: `dvc_opened`, `dvc_message`, `dvc_closed`, added with `DynamicChannels::add_listener`) and
  refused with `STATUS_UNSUCCESSFUL` otherwise, messages in one PDU or reassembled from Data First and Data PDUs, the compressed variants
  (RDP 8.0 Lite, `Rdp/Rdp8Bulk.*`, which also decompresses the RDP 8.0 segmented form the graphics pipeline uses), close from either end,
  Soft-Sync (answered with no tunnels: there is no UDP transport). The static channels are reassembled from their chunks, and what the
  client sends while the server has suspended them waits for the resume.
- **Resizing** (MS-RDPEDISP, `Rdp/RdpDisplayControl.*`): when the server opens the display control channel, the remote desktop follows
  the window. A size is sent once it has settled for half a second, within the server's limits (200 to 8192, an even width, the largest
  area), one at a time: the next goes after the server reactivated at the new size (Deactivate All and Demand Active), or kept its size.
- **Sound** (MS-RDPEA, `Rdp/RdpSound.*`) over `rdpsnd` or `AUDIO_PLAYBACK_DVC`/`AUDIO_PLAYBACK_LOSSY_DVC`: PCM at 8 and 16 bits, A-law,
  mu-law, IMA and Microsoft ADPCM, at any rate, into the system's mixer as a stream called "Remote Desktop" (it shows in the volume
  controls); training, Wave Info and Wave, Wave2, the Wave Confirm with the time the sound will have been heard, volume and pan, Quality
  Mode. With **Options > Play Remote Sound** off, the server is told not to send sound.
- **Microphone** (MS-RDPEAI, `Rdp/RdpAudioInput.*`, `AUDIO_INPUT`), only with **Options > Use Microphone** (off by default): PCM formats
  from the system's capture hub, Open and Format Change, the recorded sound in packets of the size the server asks for.
- **Drive and printer redirection** (MS-RDPEFS, `Rdp/RdpDevices.*`, `Rdp/RdpDrive.*`) over `rdpdr`. With **Options > Share Desktop
  Folder** (off by default: the remote computer can then read and change the files) `/Desktop` is the drive "Desktop", read and write:
  create with every disposition, option, access right and sharing mode, read, write, flush, close with delete-on-close, query and set
  information (basic, standard, attribute tag, end of file, allocation, disposition, rename), volume information, directory queries in the
  four classes Windows uses with its wildcards (`*`, `?`, `<`, `>`, `"`), change notifications (the folder is compared every second),
  byte-range locks (waiting ones granted when the range is freed) and the file system controls Windows asks of a redirected drive. With
  **Options > Share Printers** (on) each of the system's printers is offered with the PostScript or PCL class driver, and a print job
  goes to the printer when the remote computer closes it.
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

- RDP: Standard RDP Security; drawing orders, RemoteFX/GFX surface commands and bulk compression are not offered (the server then sends
  bitmaps, which every server supports); the graphics pipeline (MS-RDPEGFX) is not a dynamic channel listener yet; server redirection
  (load-balanced farms); auto-reconnect cookies; smart-card and Kerberos sign-in.
- RDP channels: no UDP transport (MS-RDPEMT), so Soft-Sync never moves a channel and the sound's UDP and encrypted waves are not offered;
  smart-card, serial and parallel ports are not redirected (there is no reader layer: they are not announced); printers get PostScript or
  PCL, not XPS. On the redirected drive the Windows attributes other than read-only (hidden, system, archive) cannot be kept by the file
  systems underneath (setting them answers `STATUS_NOT_SUPPORTED`), there are no 8.3 short names, byte-range locks hold only between the
  handles of the session, and change notifications come from comparing the folder each second rather than from the file system.
  Printers are called from the session's thread; that the printer drivers take a job from another thread than the print spooler's has
  not been checked on hardware.
- VNC: the anonymous-Diffie-Hellman VeNCrypt types (TLSNone, TLSVnc, TLSPlain), which need cipher suites the TLS stack does not have; the
  back and forward mouse buttons (the core protocol has no bits for them); the lock keys are brought in line only with QEMU's LED extension.
- The window shows the remote screen at its actual size with scroll bars; there is no scaling to the window yet. The lock-key state of
  this keyboard is not known to the toolkit, so it is not sent when the screen gets the focus.
- The RDP client was checked against a server written from the specifications in the host tests (`tests/RdpTest.cpp`), not against a
  Windows or FreeRDP server: none was available where it was written.

## Tests

- `tests/RdpTest.cpp`: the RDP client against a server written from the specifications, from negotiation to sign-out, with NLA, full
  licensing, the clipboard, every kind of input and a resize through display control; then every server message cut short or damaged.
- `tests/RdpChannelsTest.cpp`: the channels against server ends written from the specifications: RDP 8.0 bulk decompression against a
  compressor written from MS-RDPEGFX 3.1.9.1 (every literal and match class, far distances in the 2.5 MB history, single and multipart
  segments); dynamic channels (create, refuse, fragments, compression, close both ways, Soft-Sync, the client's fragmentation); the chunks
  and suspend/resume of static channels; display control's settling and limits; sound into a mixer over a fake device (formats, training,
  Wave Info/Wave, Wave2, confirms, volume); the microphone from a capture hub; device redirection with every drive request against a
  folder of the host, byte for byte, and a print job; every parser cut short and with bits flipped.
- `tests/CredSspTest.cpp`, `tests/CredSspTestServer.hpp`: NTLM sealing against MS-NLMP 4.2.4's vectors and CredSSP against a server that
  checks what Windows checks.
- `tests/RdpCodecsTest.cpp`: the bitmap and pointer decoders against reference encoders.
- `tests/VncTest.cpp`: the VNC client against a fake RFB server, every security type and encoding, and damaged messages.
- `tests/RemoteDesktopTest.cpp`: the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test as a user does: the
  connection row, the device options (sound, microphone, Desktop folder, printers) and the settings they give the next connection, the
  password question, the picture, keys, the mouse, the clipboard both ways, Ctrl+Alt+Del, Release Keyboard,
  disconnecting, and the messages when something goes wrong.
- `tests/vnc_live.sh` (with `tests/RemoteLive.cpp`): the VNC client against QEMU's VNC server.

Run them with `tests/run_host_tests.sh RdpTest RdpChannelsTest CredSspTest RdpCodecsTest VncTest RemoteDesktopTest`.
