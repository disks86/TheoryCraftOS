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
| `src/Network/RemoteDesktop/Rdp/` | The RDP client: `RdpSession` (the connection sequence, updates, input, the clipboard channel), `CredSsp` (Network Level Authentication with Kerberos or NTLM), `RdpLicensing` (MS-RDPELE), `RdpCodecs` (interleaved RLE, planar, pointers). |
| `src/Network/Kerberos/` | The Kerberos 5 client (RFC 4120) NLA signs in with: DER, the encryption types (`KerberosCrypto`: aes256/aes128-cts-hmac-sha1-96, aes128-cts-hmac-sha256-128, aes256-cts-hmac-sha384-192, rc4-hmac), the messages, `KerberosClient` (the AS and TGS exchanges, KDCs found through DNS SRV, referrals, the in-memory `TicketCache`), `Gss` (the GSS-API Kerberos mechanism of RFC 4121 and RFC 4757, and SPNEGO) and `ServerKdcTransport` (TCP and UDP to the KDCs over the machine's network). |
| `src/Network/RemoteDesktop/Vnc/` | The VNC client: `VncSession` and its decoders. |
| `src/Desktop/RemoteDesktop.hpp` | The window: the connection row, the remote screen (`RemoteScreenView`), menus, the status bar and the dialogs. |

New protocols plug in by deriving from `RemoteSession` (implementing `protocol_main()`, `send_input()` and `send_clipboard()`) and adding
a case to `make_session()`.

## RDP

- **Security**: TLS (1.2 or 1.3) and Network Level Authentication (CredSSP versions 2 to 6 and the binding of the TLS key), including the
  early user authorization result of `HYBRID_EX`. NLA signs in with Kerberos where the user's domain has a KDC that can be reached, as
  Windows does: a ticket for `TERMSRV/<the computer's name as typed>` (the realm from `user@domain`, `DOMAIN\user` or the domain field, a
  NetBIOS domain name found through the computer's DNS domain; the KDCs through the `_kerberos._tcp` and `_kerberos._udp` SRV records,
  else the domain's own name; PA-ENC-TIMESTAMP pre-authentication with the salt and iteration count the KDC names, the PAC asked for,
  referrals to other realms, a clock that is off corrected once from the KDC's) offered through SPNEGO (Microsoft's and the standard
  Kerberos OID, then NTLM) with mutual authentication, the binding and the credentials sealed in RFC 4121 Wrap tokens (or RFC 4757's for
  rc4-hmac) and mechListMIC both ways where RFC 4178 asks for it. The tickets are kept in memory for the session's later connections, never
  in files. Without a ticket (no KDC answers, the KDC does not know the computer's name, the computer is given by its address) NTLMv2 is
  used as before (the MIC, sealing), and a server that picks NTLM from the SPNEGO list gets NTLM inside SPNEGO. A password the KDC or the
  server refuses is asked for again and the connection made anew. Standard RDP Security (the old RC4 encryption without TLS) is not supported: such a server is told so, with how to turn on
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
computer.

## Open gaps

These are not done yet; each fails cleanly with the reason in the status bar instead of half-working:

- RDP: Standard RDP Security; drawing orders, RemoteFX/GFX surface commands and bulk compression are not offered (the server then sends
  bitmaps, which every server supports); dynamic virtual channels (so no resizing of the remote desktop while connected, no audio, no drive
  or printer redirection); server redirection (load-balanced farms); auto-reconnect cookies; smart-card sign-in (PKINIT, which needs the smart-card stack's
  certificates and keys in the Kerberos client); Kerberos armoring (FAST), which some domains require: a KDC that offers only FAST or PKINIT
  pre-authentication is reported and NTLM is used; Kerberos credential delegation (CredSSP hands over the password instead, as Windows does
  by default); a password that the KDC says has expired cannot be changed from the window (kpasswd).
- VNC: the anonymous-Diffie-Hellman VeNCrypt types (TLSNone, TLSVnc, TLSPlain), which need cipher suites the TLS stack does not have; the
  back and forward mouse buttons (the core protocol has no bits for them); the lock keys are brought in line only with QEMU's LED extension.
- The window shows the remote screen at its actual size with scroll bars; there is no scaling to the window yet. The lock-key state of
  this keyboard is not known to the toolkit, so it is not sent when the screen gets the focus.
- The RDP client was checked against a server written from the specifications in the host tests (`tests/RdpTest.cpp`), not against a
  Windows or FreeRDP server: none was available where it was written. Likewise the Kerberos client was checked against a KDC and an
  acceptor written from the RFCs in the host tests, not against Active Directory or an MIT or Heimdal KDC.

## Tests

- `tests/RdpTest.cpp`: the RDP client against a server written from the specifications, from negotiation to sign-out, with NLA, full
  licensing, the clipboard and every kind of input; then every server message cut short or damaged.
- `tests/CredSspTest.cpp`, `tests/CredSspTestServer.hpp`: NTLM sealing against MS-NLMP 4.2.4's vectors and CredSSP against a server that
  checks what Windows checks.
- `tests/CredSspTest.cpp` also runs CredSSP with SPNEGO and Kerberos against that server with a Kerberos acceptor (it opens the AP-REQ with
  the service's key and checks the GSS checksum and its flags, sends an AP-REP with a subkey, Windows' Wrap tokens and mechListMIC): every
  version, the fallbacks to NTLM (no KDC, an unknown server, an address, the server picking NTLM in SPNEGO), wrong passwords and unknown
  users, a refused AP-REQ, damaged MICs and server keys, and every SPNEGO answer cut short and damaged.
- `tests/KerberosTest.cpp`, `tests/KerberosTestKdc.hpp`: the encryption types against RFC 3961's n-fold, RFC 3962's string-to-key and CTS
  and RFC 8009's vectors (rc4-hmac checked against RFC 4757's definitions), DER, then the client against a KDC written from RFC 4120 (DNS
  SRV and the fallbacks, TCP and UDP with KRB_ERR_RESPONSE_TOO_BIG, pre-authentication, salts and iteration counts, every encryption type,
  enterprise names, KDC_ERR_WRONG_REALM, referrals and their loops, clock skew, wrong passwords, unknown and locked accounts, the cache),
  every KDC reply and message cut short and damaged, and the GSS-API tokens and SPNEGO against an acceptor written from RFC 4121 and RFC 4757.
- `tests/RdpCodecsTest.cpp`: the bitmap and pointer decoders against reference encoders.
- `tests/VncTest.cpp`: the VNC client against a fake RFB server, every security type and encoding, and damaged messages.
- `tests/RemoteDesktopTest.cpp`: the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test as a user does: the
  connection row, the password question, the picture, keys, the mouse, the clipboard both ways, Ctrl+Alt+Del, Release Keyboard,
  disconnecting, and the messages when something goes wrong.
- `tests/vnc_live.sh` (with `tests/RemoteLive.cpp`): the VNC client against QEMU's VNC server.

Run them with `tests/run_host_tests.sh RdpTest CredSspTest KerberosTest RdpCodecsTest VncTest RemoteDesktopTest`.
