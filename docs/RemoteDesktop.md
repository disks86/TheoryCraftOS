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
| `src/Network/RemoteDesktop/Rdp/` | The RDP client: `RdpSession` (the connection sequence, updates, input, the clipboard channel), `CredSsp` (Network Level Authentication with Kerberos or NTLM), `RdpSecurity` (Standard RDP Security: the server's key, the session keys, RC4 and FIPS encryption, the MACs), `RdpRedirection` (server redirection and RDSTLS), `RdpAutoReconnect` (the logon notifications and the auto-reconnect cookie), `RdpLicensing` (MS-RDPELE), `RdpCodecs` (interleaved RLE, planar, pointers), `RdpBulk` (bulk decompression), `RdpSurfaceCommands` (surface commands), `RdpRfx` (RemoteFX, with the tile decode as free functions that RemoteFX Progressive uses too), `RdpNsc` (NSCodec), `RdpGfx` (the graphics pipeline) with its codecs `RdpClearCodec`, `RdpProgressive` and `RdpAvc`. |
| `src/Network/Kerberos/` | The Kerberos 5 client (RFC 4120) NLA signs in with: DER, the encryption types (`KerberosCrypto`: aes256/aes128-cts-hmac-sha1-96, aes128-cts-hmac-sha256-128, aes256-cts-hmac-sha384-192, rc4-hmac), the messages, `KerberosClient` (the AS and TGS exchanges, KDCs found through DNS SRV, referrals, the in-memory `TicketCache`, password changes), `KerberosFast` (RFC 6113's armoring messages), `Kpasswd` (the password-change protocol of RFC 3244 and its version 1), `Gss` (the GSS-API Kerberos mechanism of RFC 4121 and RFC 4757, and SPNEGO) and `ServerKdcTransport` (TCP and UDP to the KDCs over the machine's network). |
| `src/Network/RemoteDesktop/Vnc/` | The VNC client: `VncSession` and its decoders. |
| `src/Desktop/RemoteDesktop.hpp` | The window: the connection row, the remote screen (`RemoteScreenView`), menus, the status bar and the dialogs. |
| `src/Desktop/RemoteScreenScaler.hpp` | Scale to Window: area averaging when smaller, bilinear when larger, rescaling only what changed; the mapping of the mouse back. |
| `src/Desktop/RemoteDesktopSettings.hpp` | The settings file, `/AppStore/RemoteDesktop/settings.txt`: the recent connections (RemoteApp programs too) and the view. |
| `src/Network/RemoteDesktop/Rdp/RdpRail.hpp` | RemoteApp (MS-RDPERP): the `rail` channel's PDUs, the windowing orders, window and notification icons, and `RemoteApps`, the model of a connection's remote windows. |
| `src/Desktop/RemoteApps.hpp` | RemoteApp on the desktop: `RemoteAppSession` (the model behind `IWindowsSession`, so `Win32Windows` gives each remote window a frame), `RemoteTrayIcons` (the notification icons in the taskbar), `RemoteAppHost` (one connection) and `RemoteAppDesktop` (the desktop's four). |
| `src/Desktop/RemoteProgramDialog.hpp` | File > Start Remote Program...: the computer, the user, the program, its arguments and the folder it starts in. |

## Viewing

**View > Actual Size** (`Ctrl+Alt+Page Up`) shows the remote screen pixel for pixel, with scroll bars when it is larger than the window.
**View > Scale to Window** (`Ctrl+Alt+Page Down`) fits it to the window with its shape kept, centred, the rest in the theme's backdrop; no
scroll bars. Smaller is area averaging, larger is bilinear filtering, and only the part of the picture a remote update reached is scaled
again. A click maps back to the remote pixel shown under the pointer; clicks and the wheel in the bars beside the picture go nowhere. When
the remote desktop changes size the picture takes the new shape. The choice is remembered.

## Recent connections

After a connection is made, its protocol, computer and user name (never a password) go to the top of the list on the **File** menu,
numbered `1` to `9` and `0` as their access keys, at most ten. A RemoteApp program that was started is an entry of its own ("1 ||notepad on
apps.example (RDP, alice)", with its arguments). Choosing one fills in the connection row and connects (or starts the program again). **File > Clear
Recent Connections** asks first (Cancel is the default) and empties the list. The list is kept in `/AppStore/RemoteDesktop/settings.txt`
(a text file: a header line, then `view`, `recent` and `program` lines of tab-separated fields; damaged lines are left out, and the file is written
to `settings.txt.new` and renamed, so a save cut short leaves the old or the new list).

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
  server refuses is asked for again and the connection made anew. TLS and NLA are always preferred; Standard RDP
  Security is used only when the server picks it.
- **Kerberos armoring (FAST, RFC 6113)**: a KDC that offers PA-FX-FAST is asked inside the armor of a TGT (an `IArmorSource`, such as a
  domain-joined machine's TGT, else any TGT of the realm already in the session's cache): the armor AP-REQ with a subkey and the armor key
  from KRB-FX-CF2, the req-checksum, PA-FX-COOKIE echoed, errors in PA-FX-ERROR, PA-ENCRYPTED-CHALLENGE both ways (or PA-ENC-TIMESTAMP
  inside the armor where the KDC asks for it), the strengthen key, the finished checksum over the ticket, KDC_ERR_PREAUTH_EXPIRED restarting
  the conversation, and MS-KILE's PA-PAC-OPTIONS asking for claims. A FAST TGT's TGS requests are armored with it (the PA-TGS-REQ's subkey).
  A KDC that takes only armored requests while there is no ticket to armor with (no machine account; PKINIT's anonymous armor of RFC 8062
  needs smart-card or anonymous PKINIT, which is not there) is reported as such; NTLM is tried and, if refused, the user is told why.
  KERB-AD-RESTRICTION is not sent: Windows adds it only for a machine's own sign-ins (the restriction of the logon's integrity), which this
  client does not make. PA-ENC-TIMESTAMP stays for KDCs without FAST.
- **Expired passwords**: when NLA is refused because the password has expired (the KDC's KDC_ERR_KEY_EXPIRED, or the server's
  STATUS_PASSWORD_EXPIRED or STATUS_PASSWORD_MUST_CHANGE in the TSRequest's errorCode) and the user's domain can be reached, the window asks
  for a new password (the sign-in dialog as Change Password: the new password twice, hidden; different or empty answers are refused there),
  gets a `kadmin/changepw` ticket with the old password (inside FAST where the KDC wants it) and sends the change to the domain's password
  service (`_kpasswd._tcp` and `_kpasswd._udp` SRV records, else the domain's name, port 464; version 1, then RFC 3244's 0xFF80 if the server
  answers BAD_VERSION; KRB-PRIV naming the connection's address, or the directional address over UDP). A refusal is shown in the dialog in
  plain words (Active Directory's policy: the minimum length, the history, the complexity rule, the minimum age) and the user may try again;
  once the change is made the connection is made anew with the new password. Where no KDC of the domain answers (a local account of the
  server, a domain that cannot be reached) the user is told to change the password on the remote computer (a server with NLA turned off
  shows its own change screen after signing in with the old password).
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
  ends the session; `LB_SMARTCARD_LOGON` goes on when smart cards are shared (the target's sign-in screen uses the redirected card)
  and is refused with the reason when they are not. Five redirections in a row without a session in between are a loop.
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
  Surface commands (Set Surface Bits, Stream Surface Bits, Frame Marker) with the codecs of the Bitmap Codecs capability: RemoteFX
  (MS-RDPRFX: RLGR1 and RLGR3, dequantization, the three-level inverse wavelet transform, YCbCr to RGB, regions and tilesets, image and video
  mode), NSCodec (MS-RDPNSC: run-length planes, colour loss, chroma subsampling, YCoCg) and uncompressed pictures. The uncompressed and
  NSCodec pictures of a surface command are bottom-up, as Windows' and FreeRDP's clients take them.
- **Graphics pipeline** (MS-RDPEGFX, `Rdp/RdpGfx.*`), on the dynamic channel `Microsoft::Windows::RDS::Graphics`, offered when the
  session asks for 32 bits per pixel (earlyCapabilityFlags `RNS_UD_CS_SUPPORT_DYNVC_GFX_PROTOCOL`); a server that does not open it keeps
  using the bitmap updates, surface commands and orders above. The capability sets of versions 8.0 to 10.7 (the small cache; AVC420 in
  8.1; scaled mappings allowed in 10.7), Caps Confirm, the RDP 8.0 segmented and compressed messages, Reset Graphics (the framebuffer
  takes the size, up to 16 monitors), surfaces in XRGB and ARGB created, deleted, mapped to the output and to a scaled output (area
  averaging or bilinear through `desktop::RemoteScreenScaler`, only the part a change reached scaled again), Map Surface To Window and To
  Scaled Window handed to an `IGraphicsWindows` hook (none yet: without one they end the session as unsupported), Start and End Frame with a Frame
  Acknowledge for each (the surfaces are composited onto the framebuffer at the end of a frame and the damage reported), Solid Fill,
  Surface to Surface, Surface to Cache, Cache to Surface and Evict Cache Entry with the slot and byte limits of the confirmed cache (1024
  slots and 16 MB, or 4096 and 100 MB), the Cache Import Offer of the pictures kept on disk (below) and its reply putting them in the
  slots the server names, and Delete Encoding Context. Codecs
  (`Rdp/RdpGfxCodecs.hpp`): uncompressed, planar (top-down), RemoteFX, ClearCodec (`Rdp/RdpClearCodec.cpp`: residual, bands with the
  V-bar and short V-bar caches, the uncompressed, RLEX and NSCodec subcodecs, the glyph cache), RemoteFX Progressive in Wire To Surface 2
  (`Rdp/RdpProgressive.cpp`: encoding contexts, simple, first and upgrade tiles through the SRL and RAW streams, coefficient differences,
  both band layouts and the reduce-extrapolate transform), AVC420 and AVC444 versions 1 and 2 (`Rdp/RdpAvc.cpp`: the metablocks' regions
  over the software H.264 decoder, the two 4:2:0 pictures merged back into 4:4:4 as 3.3.8.3 describes, converted with the matrix and range the
  stream's VUI names: BT.601, BT.709, BT.2020, FCC, SMPTE 240M, YCgCo and GBR, full or limited; BT.709 full range without a colour
  description) and alpha.
- **Drawing orders** (MS-RDPEGDI, `Rdp/RdpOrders.*`), over the fast path and the slow path, with the whole field encoding (field flags, zero
  field bytes, coordinate deltas, bounds and their deltas, DELTA_RECTS and DELTA_PTS):
  - primary: DstBlt, PatBlt, ScrBlt, MemBlt, Mem3Blt, their Multi forms, OpaqueRect and MultiOpaqueRect, LineTo, Polyline, PolygonSC and
    PolygonCB, EllipseSC and EllipseCB, SaveBitmap, GlyphIndex, FastIndex and FastGlyph, DrawNineGrid and MultiDrawNineGrid (the
    NineGrid transformation of Windows' DrvNineGrid: corners kept, edges and centre stretched or tiled, borders shrunk to fit, true size,
    mirroring, per-pixel alpha or a transparent colour);
  - secondary: Cache Bitmap revisions 1, 2 and 3 (uncompressed, interleaved, planar, and NSCodec and RemoteFX in revision 3), Cache Color
    Table, Cache Glyph revisions 1 and 2, Cache Brush (1 bit per pixel and colour, compressed or not);
  - alternate secondary: Create Offscreen Bitmap, Switch Surface, Frame Marker, Stream Bitmap First and Next (uncompressed or planar) and
    Create NineGrid Bitmap, and the six GDI+ orders (below).
  The caches offered: three revision 2 bitmap caches when the server's Bitmap Cache Host Support asks for them, else revision 1; the
  NineGrid cache (256 bitmaps in 2560 KB); ten glyph caches and the fragment cache (`GLYPH_SUPPORT_ENCODE`); 500 offscreen bitmaps
  in 7680 KB; 256 brushes of each kind (`BRUSH_COLOR_FULL`); six colour tables.
  **GDI+ 1.1 remoting** (`Rdp/RdpGdiPlus.*`, MS-RDPEGDI 2.2.1.3 and 2.2.2.2.1.3.6): TS_DRAW_GDIPLUS_CAPABILITYSET is sent with
  caching level one and every cache at the specification's maxima (10 graphics, 5 brush, 5 pen, 10 image and 2 image attributes entries;
  chunks of 512, 2048, 1024 and 64 bytes; an image cache of 256 chunks of 4096 bytes, 128 to an image). Draw GDI+ First, Next and End carry
  EMF+ records (with the 8-byte header servers send or MS-EMFPLUS's 12-byte one); at the End the records that refer to a cache entry (Size
  with its top bit set) are replaced by the entry, the result is checked against cbTotalEmfSize, and the records are played by the EMF+
  player (`src/Graphics/Metafile`, [Metafiles.md](Metafiles.md)) onto the current surface, the screen or an offscreen bitmap, with the
  damage it drew. The player's objects and graphics state last for the connection, as the server expects; EmfPlusSetTSGraphics and
  EmfPlusSetTSClip set the state of a drawing. Draw GDI+ Cache First, Next and End fill the five caches (GDIP_REMOVE_CACHEENTRY honoured,
  entries larger than their chunk size or the image cache refused). Contents that cannot be drawn or cached (records that do not play, a
  missing cache entry, sizes that do not add up) are not a protocol error: the client sends the GDI+ Error PDU
  (GDIPLUS_ERR_FLUSH_AND_DISABLE_DRAWGDIPLUS) once and draws no further GDI+ orders, and the server falls back to bitmaps (3.2.5.2.4).
  **Persistent bitmap caches** (`Rdp/RdpPersistentCache.*`): with the system's files the revision 2 caches are persistent. Pictures the
  server sends with a key, and the graphics pipeline's cache entries, are kept at the end of a connection in
  `/AppStore/RemoteDesktop/BitmapCache/<host>_<port>.cache` (`filesystem::layout::kRemoteDesktopBitmapCache`; at most 600, 600 and 1024
  pictures for the three caches, 5461 for the pipeline and 48 MB, the least recently used dropped). The next connection's Persistent Key
  List PDUs (at most 169 keys each) offer the keys, cache entry k being the k-th key of its cache, and a picture is read from disk the first
  time the server draws with it; the pipeline's Cache Import Offer lists its entries. The file is checksummed throughout (CRC-32C of the
  header, of every entry header and of every picture): a damaged or foreign file, or entry, is dropped, never drawn.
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
- **Dynamic virtual channels** (MS-RDPEDYC, `Rdp/RdpDynamicChannels.*`) over `drdynvc`: capabilities versions 1 to 3, channels opened by
  name for a listener (`IDynamicChannelListener`: `dvc_opened`, `dvc_message`, `dvc_closed`, added with `DynamicChannels::add_listener`) and
  refused with `STATUS_UNSUCCESSFUL` otherwise, messages in one PDU or reassembled from Data First and Data PDUs, the compressed variants
  (RDP 8.0 Lite, `Rdp/Rdp8Bulk.*`, which also decompresses the RDP 8.0 segmented form the graphics pipeline uses), close from either end,
  Soft-Sync (the UDP tunnels that are ready are switched to, and the channels listed for them move there). The static channels are
  reassembled from their chunks, and what the client sends while the server has suspended them waits for the resume.
- **Auto-detection and heartbeats** (MS-RDPBCGR 2.2.14, 2.2.16, `Rdp/RdpMultitransport.*`): the client offers the MCS message channel,
  `SUPPORT_NETCHAR_AUTODETECT`, `SUPPORT_HEARTBEAT_PDU` and `CONNECTION_TYPE_AUTODETECT`; RTT Measure Requests are answered, Bandwidth
  Measure Start/Payload/Stop are counted and answered with the Results (connect-time, continuous, and in the reliable and lossy tunnels'
  subheaders), Network Characteristics Results are kept, and a server whose heartbeats stop for their count2 periods ends the connection
  as lost (so that it is made again).
- **UDP transport** (MS-RDPEMT, MS-RDPEUDP; `Rdp/RdpMultitransport.*`, `Rdp/RdpUdp.*`, `Tls/DtlsClient.*`): over TLS the client offers
  `TS_UD_CS_MULTITRANSPORT` with UDPFECR, UDPFECL and SOFTSYNC_TCP_TO_UDP. An Initiate Multitransport Request makes a tunnel: an RDP-UDP
  connection to the server's address and TCP port (SYN with correlation ID and SYNEX, versions 1 and 2, MTU 1132 to 1232, ACK vectors,
  acks of acks, retransmission with RTO backoff, NewReno-style congestion control with CN/CWR, FEC packets sent and single losses
  recovered from them, keepalives, the 65 s peer timeout; RDP-UDP-R as an ordered stream, RDP-UDP-L as datagrams with a reorder timer),
  TLS over the reliable stream or DTLS 1.2 (RFC 6347: cookies, epochs, the replay window, fragmented and retransmitted flights) over the
  lossy datagrams, a server certificate that must be the TCP connection's, byte for byte, and the Tunnel Create Request and Response. Then
  the Initiate Multitransport Response says S_OK, and Soft-Sync moves the channels (the graphics pipeline to the reliable tunnel,
  `AUDIO_PLAYBACK_LOSSY_DVC` to the lossy one). Any failure before (no UDP, no answer in 10 s, a TLS failure, another certificate, a
  refused tunnel, a server without Soft-Sync) is answered E_ABORT once, and the session stays on TCP; a tunnel lost later sends its
  channels back to TCP.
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
  information (basic, standard, attribute tag, alternate name, end of file, allocation, disposition, rename), volume information, directory
  queries in the four classes Windows uses with its wildcards (`*`, `?`, `<`, `>`, `"`), change notifications, byte-range locks (waiting
  ones granted when the range is freed) and the file system controls Windows asks of a redirected drive. The hidden, system and archive
  attributes are kept where the volume keeps them (FAT and NTFS natively, ext in Samba's `user.DOSATTRIB`, the RAM file system in memory).
  Names have 8.3 short names made the way Windows makes them (`Rdp/RdpShortNames.*`: `LONGFI~1.HTM`, from the fifth on two characters,
  the checksum of RtlGenerate8dot3Name and `~N`), kept for the session and never given twice in a folder; a path may use them. Change
  notifications come from the file system's watches (`IFileSystem::add_watch`) as the change happens, with the old and new names of a
  rename, and changes between two requests wait for the next one as on NTFS; a file system without watches is compared every second. With
  **Options > Share Printers** (on) each of the system's printers is offered with the PostScript or PCL class driver, and a print job
  goes to the printer when the remote computer closes it. With the Easy Print driver in the environment (`SessionEnvironment::easy_print`,
  set by `main.cpp`) the printers are also announced with `RDPDR_PRINTER_ANNOUNCE_FLAG_XPSFORMAT`; a server that uses Easy Print sends
  `DR_PRN_USING_XPS` (MS-RDPEPC) for the printer, and from then on its jobs are XPS documents, rendered on close through
  `document::xps::build_xps_job` with the job's print ticket (paper, orientation, copies, two sides, colour, resolution, tray, draft) as
  PostScript or PCL for the printer. A job that is not XPS fails the close with `STATUS_FILE_CORRUPT_ERROR`, one the renderer cannot print
  with `STATUS_NOT_SUPPORTED`, a printer that takes no job with `STATUS_PRINT_QUEUE_FULL`, too large with `STATUS_INSUFFICIENT_RESOURCES`.
- **Easy Print** (MS-RDPEXPS, `Rdp/RdpXps.*`, `EasyPrint.*`, `Document/Xps/XpsPrintDriver.*`, `Document/Xps/XpsEasyPrint.*`) on the
  dynamic channels `TSVCTKT` (the Print Ticket interface: supported versions, bind, the device namespace, print ticket to DEVMODE and
  back, print capabilities, capabilities from a ticket, validation) and `XPSRD` (the printer driver interface: init, all device
  capabilities, DEVMODE conversion, one device capability, document properties, the asynchronous document and printer properties with
  their callback interfaces, cancel, move, the MXDC PDEV adjustment). Query Interface is answered with the failure QI_RSP, Release
  without a reply; an unknown function gets the header alone; a message on an interface the server was never given, or one that does not
  parse, closes the channel; on the driver interface nothing is served before INIT_PRINTER_REQ. Every answer comes from the real printer
  (`hardware::PrinterInfo`): Print Schema PrintCapabilities and PrintTicket XML (UTF-8 or UTF-16 in, UTF-8 out), and this driver's
  DEVMODEW (220 public bytes, `dmSpecVersion` 0x401, and 8 private ones signed `TCXP`; foreign DEVMODEs give their public members, as
  `dmFields` and `dmSize` allow). The printing preferences and printer properties a remote program opens come up here as a dialog
  (`Desktop/RemotePrintDialog.*`, one at a time, through `PrintPrompts`); the server can move it and withdraw it, and a callback the
  server does not answer within 60 seconds closes the channel (3.1.2).
- **Smart-card redirection** (MS-RDPESC, `Rdp/RdpSmartCard.*`) over `rdpdr`. With **Options > Share Smart Cards** (on) this computer's
  smart-card readers are announced as the device `SCARD` (type 0x20, with the smart-card capability set and `SpecialTypeDeviceCap` 1),
  and every `SCARD_IOCTL_*` the remote computer's winscard sends goes to the resource manager: the call's structure is decoded from the
  RPC type serialization (NDR) with every count, pointer and string checked, and the return structure is encoded back. Calls that wait
  (GetStatusChange with a time-out, BeginTransaction on a card another handle holds) are kept and answered from the channel's poll;
  Cancel and ReleaseContext end them. The remote computer reaches only the contexts it established and the cards it connected; the session
  ending releases them. See [SmartCards.md](SmartCards.md).
- **Serial and parallel ports** (MS-RDPESP over `rdpdr`, `Rdp/RdpSerial.*`), only with **Options > Share Serial Ports** (off by default):
  each of the system's serial ports as COM1, COM2, ... and parallel ports as LPT1, ..., answered as serial.sys and parallel.sys answer:
  one handle at a time, reads with every SERIAL_TIMEOUTS mode (at once, the first byte or a time, total and interval timeouts ending with
  `STATUS_TIMEOUT`), writes done when the hardware has every byte (or the write timeout), every `IOCTL_SERIAL_*` code serial.sys takes
  (baud rate, line control, special characters, handflow with its checks, DTR and RTS, break, XON/XOFF, immediate characters,
  XOFF_COUNTER, wait masks and WAIT_ON_MASK, purge, comm status with ERROR_ABORT, properties, statistics, the modem control and FIFO
  registers, LSRMST_INSERT), and on LPTn compatibility mode writes, nibble mode reads, the status, the IEEE 1284 Device ID and the mode
  negotiation. The 16550 driver does the flow control, special characters and events itself; a USB adapter takes plain settings only.
- **Ending**: the server's error info is shown in the status bar ("Another user connected to the session."); signing out or disconnecting
  on the remote computer ends the session normally.

## RemoteApp

**File > Start Remote Program...** runs one program of an RDP server (a Remote Desktop Session Host with RemoteApp programs published, or a
Windows computer that allows unlisted programs) as windows of this desktop instead of showing the remote desktop in the window (MS-RDPERP).
The dialog asks for the computer, the user name, the program (a path such as `C:\Windows\notepad.exe`, or a published program's alias such as
`||notepad`), its arguments and the folder it starts in; the arguments and the folder may use the remote computer's `%VARIABLES%`, and paths
of this computer's redirected drive are translated. The Remote Desktop window then shows the connection's state, and **Disconnect** ends it
with all its windows.

- **The connection**: the client info says `INFO_RAIL` (no `INFO_MAXIMIZESHELL`), the confirm active carries the Remote Programs capability
  set (`TS_RAIL_LEVEL_SUPPORTED` with shell integration, language IME sync, server-to-client IME sync, hide minimized
  windows, window cloaking and handshake ex; not the docked language bar, which the desktop has nowhere to dock) and the Window List capability set (`TS_WINDOW_LEVEL_SUPPORTED_EX`, three icon
  caches of twelve entries); a server that answers without them, or that does not open the `rail` channel, ends the session with the reason.
  The remote desktop is the size of the desktop's window area, so a remote window's place is where its frame goes.
- **The rail channel** (`Rdp/RdpRail.*`): Handshake and HandshakeEx, Client Information, the System Parameters (the work area, the
  keyboard cues and preferences, high contrast, the display and the taskbar), Client Execute and its Execute Result (a refusal is said in the
  window and ends the connection; a reconnection does not start the program twice), Activate, System Command, System Menu, Notify Event,
  Window Move with Min Max Info and Local Move/Size (a move or size the program starts from its own title bar or border is run with the
  desktop's mouse), Snap Arrange, Get AppId and its response, Language Bar, Language/IME, Compartment, Z-Order Sync, Cloak, Power Display,
  Text Scale, Caret Blink and Taskbar Info.
- **The windowing orders** (alternate secondary order 0x0B): new and existing windows with every field, deletion, window icons at every depth
  with the AND mask and the cached icons, notification icons (tooltips, balloons, icons), and the monitored and non-monitored desktop.
- **The pictures**: with the graphics pipeline, Map Surface To Window and Map Surface To Scaled Window give each window its own surface;
  without it, each window is cut from the session's framebuffer within the window's visible region.
- **On the desktop** (`Desktop/RemoteApps.*`): each remote window is a frame of the window manager made by the same code as Windows, X11 and
  Wayland programs' (`Win32Windows`): a taskbar button with the window's icon and title, Alt+Tab, the stacking; popups (menus, tooltips) and
  owned windows have no taskbar button. Moving, sizing, minimizing, maximizing, restoring and closing a frame are asked of the server, which
  answers with the window's new state; the keyboard and the mouse go to the session while a remote frame is active or under the pointer, in
  the remote desktop's coordinates. The program's notification icons are in the taskbar's status area with their tooltips: a click, the
  secondary click, and from the keyboard Space or Enter (NIN_KEYSELECT), Shift+F10 or the Menu key (WM_CONTEXTMENU) are told to the
  program; Left, Right, Home and End move between icons. Balloons become the desktop's notifications (shown between 10 and 30 seconds; a
  click on one is told to the program). Up to four RemoteApp connections are shown at once.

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
- **Fence** (TigerVNC, pseudo-encoding -312, message 248 both ways): a server's fence is answered with the flags this end knows
  (BlockBefore, BlockAfter, SyncNext; Request cleared) and the same payload of up to 64 bytes. The client takes the server's messages in
  order, so what was asked to be finished before or after the fence is. The client sends fences of its own (Request and BlockBefore,
  payload "TCOS" and a sequence number, one at a time) after input: the answer gives the round trip and confirms the input before it.
  While more than 2 KiB of input is unconfirmed, pointer moves that change no button are held, the latest only, and sent with the next
  other input or when the answer comes; keys and buttons are never held.
- **ContinuousUpdates** (pseudo-encoding -313): the server's first EndOfContinuousUpdates says it has them; after the first update the
  client sends EnableContinuousUpdates for the whole framebuffer and stops asking for incremental updates (TigerVNC's viewer does the same).
  A new framebuffer size (SetDesktopSize, a server-side resize) is asked for once in full and the region enabled again at the new size.
  When the window is hidden or minimised the updates are turned off, and on again when it is shown. A server that ends them unasked
  gets incremental requests again. TigerVNC's server offers them only to a client that asked for Fence too, which this one does.
- **Sound**: QEMU's audio extension (pseudo-encoding -259, QEMU client message 255 subtype 1), asked for only when **Play Remote Sound**
  is on (the same option as RDP's) and the system has a mixer: once the server acknowledges it, the client sets S16 stereo 48 kHz and
  turns the stream on; the server's begin, data (a multiple of 4 bytes, up to 1 MiB) and end messages play through a mixer stream.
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
computer. `Ctrl+Alt+Page Up` and `Ctrl+Alt+Page Down` (Actual Size, Scale to Window) also work while the screen has the keyboard, and are
not sent.

When the screen gets the keyboard, and when a connection is made while it has it, the remote computer's Caps Lock, Num Lock and Scroll
Lock are brought in line with this keyboard's (RDP's synchronize event; VNC through QEMU's LED state, see below). The keyboard drivers
keep the lock state (`IKeyboard::locks()`), light the LEDs and share it among all keyboards: PS/2 with `0xED`, USB HID with the boot
output report, virtio-input with EV_LED events on its status queue (queue 1, for a device that reports EV_LED codes), and Bluetooth with
the keyboard's LED output report from its report map (HIDP: DATA|Output on the interrupt channel, with the report id when the device
numbers its reports; HID over GATT: a write of the Report characteristic whose Report Reference names that output report, or of the Boot
Keyboard Output Report in boot mode). The toolkit has it as `Window::lock_keys()`, `caps_lock()`, `num_lock()` and `scroll_lock()`.

## Open gaps

These are not done yet; each fails cleanly with the reason in the status bar instead of half-working:

- RDP: GDI+ remoting is tested only against the fake server and orders written from the specification (no Windows server with GDI+
  remoting was available); how a reference to a cached entry counts in cbTotalEmfSize (the entry's records as they were sent) and the
  life of GDI+ objects across Draw GDI+ orders (kept for the connection) are read from the specification, which does not spell them out.
  Text of EmfPlusDrawDriverString with glyph indices is drawn with the closest bundled font, whose glyph indices may differ from the
  server's font. See [Metafiles.md](Metafiles.md) for the metafile players' own gaps. The DrawNineGrid Cache Error PDU is never sent (a NineGrid bitmap that does not fit ends the session as a protocol
  error); in the graphics pipeline, QoE Frame Acknowledge is not sent (it is optional); the Frame Acknowledge capability of surface
  commands is not offered (frame markers are taken and need no acknowledgement); smart-card sign-in to the network level authentication itself (PKINIT and CredSSP's
  TSSmartCardCreds: the card can be used on the remote sign-in screen through the redirection, but not to authenticate before the session);
  FAST armor without a TGT to armor with (PKINIT anonymous armor, RFC 8062: a domain that requires FAST is reported when the computer has
  no ticket of the domain); Kerberos credential delegation (CredSSP hands over the password instead, as Windows does by default).
- RDP UDP: TRANSPORTTYPE_UDP_PREFERRED (static channels over UDP) and MS-RDPEUDP2 (RDP-UDP version 3) are not offered; servers without
  Soft-Sync (RDP 8.0) are refused (E_ABORT, the session stays on TCP); DTLS 1.0 and the CBC suites are not offered over the lossy tunnel;
  the sound's own UDP and encrypted waves (MS-RDPEA wDGramPort) are not offered. The UDP client has been tested only against the server
  ends of the tests, written from the specifications, not against a Windows server.
- Easy Print: MXDC_GETPDEV_ADJUSTMENT_REQ is checked and answered with no adjustments (this driver needs none); an XPS job is rendered on
  the session's thread when it is closed, so a long job holds the session up while it renders; it has been tested only against the
  server end of `tests/RdpChannelsTest.cpp`, written from MS-RDPEXPS and MS-RDPEPC, not against a Windows server. On the redirected drive hidden and system cannot be kept on BeFS, revision 0 ext
  volumes and the read-only file systems (setting them, or creating a file with them, answers `STATUS_NOT_SUPPORTED`); short names are the
  session's, not written to the volume (another program on this computer does not see them, and a FAT volume's own short names are not
  read); byte-range locks hold only between the handles of the session; the file systems report one kind of modification, so a request
  watching any of attributes, size, last write, last access or creation is told of every modification. Serial ports: a USB adapter (CDC-ACM)
  has no flow control, special characters, MCR or FIFO registers (those requests answer `STATUS_NOT_SUPPORTED` or
  `STATUS_INVALID_DEVICE_REQUEST`) and its events are worked out from its lines and counters, without EV_RXFLAG; IOCTL_SERIAL_GET/SET_COMMCONFIG
  answer `STATUS_INVALID_DEVICE_REQUEST` as serial.sys does. Parallel ports: no EPP or ECP modes; the nibble mode reads and the Device ID
  have been checked against the test's peripheral only, not on hardware.
  Printers are called from the session's thread; that the printer drivers take a job from another thread than the print spooler's has
  not been checked on hardware.
- VNC: the lock keys are brought in line only with QEMU's LED extension (no other server says what its locks are); the back and forward
  buttons only reach servers with the ExtendedMouseButtons extension; the Extended Clipboard carries text only: RTF, HTML and pictures
  are declined because the system clipboard (`kernel::Clipboard`) holds only text or an image, with no formats beside them to put RTF
  or HTML in. Fence and ContinuousUpdates are tested against the fake server only: QEMU's VNC server has neither, and no TigerVNC server
  is available here.
- The RDP client was checked against a server written from the specifications in the host tests (`tests/RdpTest.cpp`), not against a
  Windows or FreeRDP server: none was available where it was written. Likewise the Kerberos client was checked against a KDC and an
  acceptor written from the RFCs in the host tests, not against Active Directory or an MIT or Heimdal KDC.

## Tests

- `tests/RdpTest.cpp`: the RDP client against a server written from the specifications, from negotiation to sign-out, with NLA, full
  licensing, the clipboard, every kind of input and a resize through display control; then every server message cut short or damaged. Standard RDP Security with a server
  side written from the specification (not with `RdpSecurity`): the client random decrypted with the server's private key, every MAC
  checked, the key updates after more than 4096 packets each way, each method and level, the proprietary certificate and the X.509 chain,
  licensing encrypted and not; server redirection in both forms (unreachable first address, routing token, cluster data, credentials,
  the pinned certificate, RDSTLS, `LB_NOREDIRECT`, the TsvUrl, the loop limit, smart-card sign-in with and without shared readers); automatic reconnection (TLS and Standard RDP
  Security, a failed attempt, the Auto-Reconnect Status PDU, no reconnection after a sign-out, every attempt failing); the new parsers
  truncated and with bits flipped.
- `tests/RdpUdpTest.cpp`: RDP-UDP against a server end written from MS-RDPEUDP: the specification's FEC example (coefficients, the FEC
  payload, the recovered packet) and example datagrams, the SYN's layout, versions and MTUs, lost SYN+ACK ACKs, no answer, transfers both
  ways with datagrams dropped, duplicated and reordered, CN and CWR, FEC recovery, the lossy mode's gaps, the retransmit limit and the
  silent peer, and every datagram cut short and bit-flipped.
- `tests/DtlsTest.cpp`: the DTLS 1.2 client against a DTLS server written from RFC 6347 (`tests/DtlsTestServer.hpp`): AES-GCM and
  ChaCha20-Poly1305, the cookie, tiny fragments out of order, lost flights both ways, replayed and damaged records, close_notify, an
  untrusted certificate, a wrong Finished, the retransmission limit, and every handshake datagram cut short and bit-flipped.
- `tests/RdpMultitransportTest.cpp`: every Auto-Detect Request type on each path, tunnel PDUs, and reliable and lossy tunnels made end
  to end against RDP-UDP, TLS and DTLS server ends (held PDUs before Soft-Sync, data both ways, auto-detection in a tunnel, a second
  request, the silent server), and the fallbacks (UDP blocked, no answer, another certificate, a refused Tunnel Create, no Soft-Sync, a
  request that is not valid); `tests/RdpTest.cpp` has the message channel in a whole session (RTT and bandwidth answered, the heartbeat,
  multitransport refused with no UDP and the session going on over TCP).
- `tests/RdpRailTest.cpp`: RemoteApp without a connection: every client PDU byte for byte with the limits of Client Execute, every windowing
  order and icon depth, the model (z-order, visible parts, changes and repaints, icon caches, Min Max Info, Local Move/Size, window surfaces),
  the channel's server PDUs and answers; every parser cut short at each byte and with each bit flipped. `tests/RdpTest.cpp` runs a RemoteApp
  connection against its server end (the capability sets, `INFO_RAIL`, the handshake, Client Execute, windows, icons, a notification icon
  and a balloon, activation, minimizing, moves limited by Min Max Info, keys and the pointer, closing; a refused program; a server without
  RemoteApp). `tests/GuiTest.cpp` shows a model's windows on the desktop (a frame with a taskbar button and the window's picture, a popup
  without one, the notification icon worked from the keyboard, activation and Close as RAIL PDUs, the frames gone with the windows and with
  the connection); `tests/RemoteDesktopTest.cpp` keeps programs in the recent connections.
- `tests/RdpChannelsTest.cpp`: the channels against server ends written from the specifications: RDP 8.0 bulk decompression against a
  compressor written from MS-RDPEGFX 3.1.9.1 (every literal and match class, far distances in the 2.5 MB history, single and multipart
  segments); dynamic channels (create, refuse, fragments, compression, close both ways, Soft-Sync with and without ready tunnels, the
  channels' PDUs over a tunnel and back to TCP, the lossy tunnel's lost pieces, the client's fragmentation); the chunks
  and suspend/resume of static channels; display control's settling and limits; sound into a mixer over a fake device (formats, training,
  Wave Info/Wave, Wave2, confirms, volume); the microphone from a capture hub; device redirection with every drive request against a
  folder of the host, byte for byte, and a print job; the drive on the RAM file system (hidden, system and archive kept and refused, the
  NTFS overwrite rule, short names in listings, FileAlternateNameInformation and paths, watch notifications with renames, buffering between
  requests, the filter, the overflow and the cleanup); the 8.3 names (validity, RtlGenerate8dot3Name's checksum, every candidate form,
  collisions, stability, 2000 names alike); a serial port against a fake driver (every IOCTL_SERIAL_* code and its errors, each timeout
  mode, writes, flushes, immediate characters, XOFF_COUNTER's three endings, wait masks with reported and worked-out events, purge,
  ERROR_ABORT, close and drain) and a parallel port against a fake peripheral, both through the channel (announce, CAP_PORT_TYPE,
  routing, a refused device); Easy Print: the XPS announce flag (and its absence without a driver), every TSVCTKT and XPSRD exchange byte
  for byte against MS-RDPEXPS's layouts (the DEVMODE's members, the 36 device capabilities, the Print Schema documents), the dialogs'
  callbacks with OK, cancel by the server, move, release by the server, the 60-second limit and no interface to ask, XPS jobs through
  `DR_PRN_USING_XPS` reaching a fake PostScript and PCL printer with the ticket's copies and two sides, the close's errors, every message
  and a job cut short and with bits flipped, and `PrintPrompts` between two threads; every parser cut short and with bits flipped.
- `tests/RemoteDesktopTest.cpp` also checks the Easy Print dialog: the printer's settings shown, OK, Escape, moved and withdrawn by the
  server, and the read-only printer properties.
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
  PRF and KRB-FX-CF2 against MIT krb5's results for every encryption type; FAST against the test KDC's armor (a machine TGT and a cached
  TGT as armor, encrypted challenge both ways, the cookie, PA-ENC-TIMESTAMP inside the armor, PA-FX-ERROR, KDC_ERR_POLICY to unarmored
  requests, an expired cookie, a wrong finished checksum, nonce or KDC challenge, a missing strengthen key, no armor at all) and every armored
  reply cut short and damaged; kpasswd against a password service written from RFC 3244 (both versions, TCP and UDP, every result code,
  Active Directory's policy refusals as the 30-byte blob and as text, a KRB-ERROR answer, an AP-REP subkey, a wrong AP-REP, no service), its
  replies cut short and damaged, and each new parser (KrbFastResponse, PA-FX-FAST-REPLY, KRB-PRIV, EncKrbPrivPart, the kpasswd reply and
  result) cut at every byte and with every bit flipped.
- `tests/RdpTest.cpp` changes an expired password through a test KDC and password service (the KDC's KEY_EXPIRED and the server's
  STATUS_PASSWORD_MUST_CHANGE, a policy refusal asked again, no domain, the user cancelling); `tests/RemoteDesktopTest.cpp` and the UI
  guide test drive the Change Password dialog (different passwords, the refusal wrapped in its note, Cancel).
- `tests/RdpGfxTest.cpp`: the graphics pipeline against a server end written from MS-RDPEGFX: the capability sets, the PDU flow (surfaces,
  frames and their acknowledgements, fills, surface and cache copies, eviction, Reset Graphics, deletion, the refused mappings) checked on the
  framebuffer; each codec through a reference encoder written from the specification: ClearCodec (residual, bands with mirrored V-bar and
  short V-bar caches, every subcodec, glyphs, cache resets), RemoteFX Progressive (first passes, upgrades through SRL and RAW, differences,
  regions, both transforms, the reduce-extrapolate one against a reference written from the lifting equations), AVC420 and AVC444 versions
  1 and 2 (pictures coded by the software H.264 encoder, the expected pictures made from its reconstructions), planar, alpha, uncompressed
  and RemoteFX; every colour matrix of H.264 Table E-5 in both ranges against its floating-point definition; scaled output (identity,
  up and down, partial updates), the window hook's mapping, updates and unmapping; the Cache Import Offer of a store a first session
  saved and its reply drawn from; then every PDU and codec stream cut short and with bits flipped. `tests/RdpTest.cpp` opens the pipeline
  from its server and checks a frame on the session's framebuffer, and runs two sessions over one RAM filesystem: the second lists the
  key the first kept and draws the picture from disk (the capability flags checked both with and without files).
- `tests/RdpCodecsTest.cpp`: the bitmap and pointer decoders against reference encoders.
- `tests/RdpOrdersTest.cpp`: the drawing orders through a reference encoder written from MS-RDPEGDI (every primary order, field deltas,
  zero field bytes, bounds with deltas, DELTA_RECTS and DELTA_PTS, the secondary and alternate secondary orders), drawn and compared pixel by
  pixel with reference rasterizers: all 256 ROP3 codes from their truth tables, lines against Windows' Bresenham in closed form, polygons
  and ellipses by testing every pixel centre, glyphs bit by bit; the bitmap (revisions 1, 2 and 3), colour table, brush, glyph, fragment and
  offscreen caches, 8- and 16-bit sessions; NineGrid bitmaps streamed in blocks (raw and planar) and drawn stretched, shrunk, tiled with a
  transparent colour, with per-pixel alpha and mirrored, at true size and clipped by MultiDrawNineGrid, against a reference transformation;
  the persistent caches (keys kept and listed in Persistent Key List PDUs of at most 169 keys with their totals and flags, a MemBlt read
  from disk, other colour depths ignored) and their file cut at every length and with every bit flipped (all of it dropped); then every
  order cut short (each prefix must fail) and with bits flipped. GDI+ remoting: the capability set byte for byte, Draw GDI+ End alone
  and First/Next/End split inside records (8- and 12-byte record headers), brushes and graphics state cached in pieces and referenced
  (with GDIP_REMOVE_CACHEENTRY), drawing on an offscreen bitmap shown by MemBlt, pixels compared with rectangles painted by their pixel
  centres; every kind of wrong contents (cbTotalEmfSize, missing or unknown cache entries, records of the wrong cache, entries over their
  chunk size, records that do not play, a Next without a First) reporting the Error PDU once and disabling GDI+; every order cut short and
  with bits flipped.
- `tests/MetafileTest.cpp`: the EMF+, EMF and WMF players (see [Metafiles.md](Metafiles.md)).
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
  Clipboard both ways (caps, notify, request, peek, provide in both zlib styles) with truncated and damaged messages. Fences (every flag
  combination echoed with its payload, the block semantics, the client's own round trips, the held pointer moves), ContinuousUpdates
  (enabling, a server without them, a resize, the window hidden and shown, the server ending them) and QEMU audio, each with truncated and
  bit-flipped messages.
- `tests/RemoteDesktopTest.cpp`: the window against docs/UserInterfaceGuidelines.md, working a VNC server of the test as a user does: the
  connection row, the device options (sound, microphone, Desktop folder, printers, serial ports) and the settings they give the next connection, the
  password question, the picture, keys, the mouse, the clipboard both ways, Ctrl+Alt+Del, Release Keyboard,
  disconnecting, and the messages when something goes wrong; Scale to Window (the picture, the letterbox, the mouse mapped back, a remote
  resize), the recent connections (saved, chosen by the keyboard, cleared after the question), the lock keys sent on focus; and the
  settings file cut short and bit-flipped.
- `tests/GuiTest.cpp`: the scaler's values and partial rescaling, the lock-key state of the drivers, the composite keyboard and the
  window, and digit access keys in menus.
- `tests/vnc_live.sh` (with `tests/RemoteLive.cpp`): the VNC client against QEMU's VNC server, including VeNCrypt TLSNone and TLSVnc over
  QEMU's GnuTLS anonymous credentials (groups of 2048 and 1024 bits), its Extended Clipboard caps, that it offers neither Fence nor
  ContinuousUpdates (the client keeps asking for updates), and its audio extension with an audiodev (`-audiodev none`).
- The keyboard LEDs: `tests/InputHotplugTest.cpp` (the virtio-input status queue against a device made of the queue's rings),
  `tests/ClassicHidTest.cpp` (HIDP output report on the interrupt channel), `tests/BluetoothStackTest.cpp` (the LED report found in report
  maps and built, cut and bit-flipped maps, HID over GATT writes).

Run them with `tests/run_host_tests.sh RdpTest RdpOrdersTest RdpChannelsTest RdpGfxTest CredSspTest KerberosTest RdpCodecsTest RdpBulkTest RdpRfxTest VncTest RemoteDesktopTest GuiTest InputHotplugTest ClassicHidTest BluetoothStackTest`.
