# VPN

TheoryCraftOS connects to virtual private networks in the kernel: the protocols, the routing of the system's traffic through them and the
saved connections are a kernel service (`network::vpn`), and the desktop shows and drives it.

## Using it

- **The padlock next to the clock** shows the state at a glance: closed while a VPN connection is up, open while none is, three dots
  while one is connecting or reconnecting, a bar while the kill switch holds traffic back, and a house while a GlobalProtect connection
  found this computer inside the corporate network, where no tunnel is needed ("Inside the corporate network"). Its tooltip says which
  connection.
  - A click (or Space and Enter when it has the keyboard focus) opens **VPN Connections**.
  - A secondary click opens its menu: every saved connection (the one in use is checked; choosing one connects to it, ending the one
    in use), **Disconnect**, **New VPN Connection...** and **VPN Connections**.
  - The padlock is hidden on a system without the VPN service.
- **VPN Connections** (also in the Start menu) lists the saved connections with their type and state, and shows how the one in use is
  doing: its state, server, addresses, DNS servers, traffic, how long it has been up, and its log.
  - **New...**, **Import...** (a WireGuard `.conf` or an OpenVPN `.ovpn` file), **Properties** and **Delete** (it asks first, with Cancel
    the default) for the list; **Connect** and **Disconnect** for the connection. Enter or a double click on a connection connects.
  - **Import Again...** (a button, and in the list's menu) reads an imported connection's file once more, with the files it names
    (its path is kept as `imported_from`), and opens its properties with what the file says now; OK replaces the settings, keeping
    the connection's name and the choices the file does not make (tunnel, kill switch, DNS, start-up), and Cancel leaves it as it was.
  - **Master Password...** sets or changes the password that encrypts saved passwords and keys. "Forgot It..." deletes every saved
    secret so that one can start again.
- **The properties dialog** has the tabs General (name, type, server, port, connect at start-up, reconnect), Sign In (user, password,
  certificates and keys, pre-shared key), Network (full or split tunnel, routes, excluded routes, local network access, kill switch,
  DNS servers and domains, ignoring the server's DNS or routes, MTU), the protocol's own tab, and Advanced (any other setting, as
  `name = value` lines).
- **Questions while connecting** — a password or key that is not saved, a one-time code, the master password, or a server certificate
  nothing vouches for — are asked in a dialog. "Save and Connect" keeps a typed secret in the vault. Disconnecting answers an open
  question with Cancel.
- Connections coming up, failing and dropping are announced in a toast (kept in Notifications).

## Protocols

| Type | Transport | Sign in | Notes |
| --- | --- | --- | --- |
| WireGuard | UDP 51820 | key pair, optional preshared key | `.conf` import |
| OpenVPN 2.4–2.6 | UDP or TCP 1194, through an HTTP (Basic, Digest, NTLM) or SOCKS 5 proxy | certificate or PKCS #12 bundle, user and password, challenge/response, auth-token | `.ovpn` import with the files it names; `<connection>` failover; tls-auth, tls-crypt, tls-crypt-v2; peer-fingerprint, verify-hash, crl-verify; LZ4 / LZO, fragment, static key, dev tap |
| IKEv2/IPsec | UDP 500/4500, or TCP 4500 (RFC 9329) always or as a fallback | certificate, EAP-MSCHAPv2 (with password change), EAP-TLS (TLS 1.2 and 1.3, session resumption), PEAPv0 and PEAPv1 (MSCHAPv2, GTC or EAP-TLS inside, crypto binding, fast reconnect), EAP-TTLS (PAP or MSCHAPv2, with password change), EAP-GTC, EAP-MD5 (only when named), pre-shared key | NAT traversal, rekeying, fragmentation, MOBIKE (with the server's additional addresses), redirects, IPComp, split DNS (RFC 8598), ML-KEM as the main key exchange (draft-ietf-ipsecme-ikev2-mlkem) and as additional key exchanges in IKE_INTERMEDIATE and in rekeys (IKE_FOLLOWUP_KE; RFC 9242, RFC 9370), childless initiation (RFC 6023), MODP-3072/4096, Curve25519 and Curve448 (RFC 8031) |
| L2TP/IPsec | UDP 1701 in IPsec (IKEv1) | user and password over PPP (MS-CHAPv2, PEAP), EAP-TLS; pre-shared key or certificate for IPsec | |
| SSTP | TLS 443 | user and password over PPP (MS-CHAPv2, PEAP), EAP-TLS (TLS 1.2 and 1.3) | crypto binding keyed by the sign-in |
| AnyConnect / OpenConnect | TLS 443 and DTLS | user and password, client certificate, one-time codes, SAML single sign-on, legacy forms, HTTP Basic | DTLS PSK-NEGOTIATE or the legacy DTLS; LZ4, LZS, deflate; a truthful CSD host scan report |
| Fortinet SSL VPN | TLS 443 and DTLS 1.2 | user and password with FortiToken, e-mail or SMS codes and FortiToken Mobile push, client certificate, single sign-on (SAML) | PPP in Fortinet's framing; split routes, DNS servers and suffixes, and split DNS by domain (every `<split-dns>` rule with its own servers) from the XML configuration |
| GlobalProtect | TLS 443, ESP over UDP 4501 (IPv4 or IPv6) | user and password (an expired one changed in place), two-factor challenges, client certificate, SAML single sign-on | portal and gateway, internal host detection and internal gateways, ESP (AES-CBC with HMAC-SHA1/SHA256/MD5, AES-GCM) with the HTTPS tunnel as the fallback, HIP report |
| PPTP | TCP 1723 and GRE | MS-CHAPv2, PEAP or EAP-TLS with MPPE | weak: the dialog says so; only for old servers |

Each protocol's settings header lists the settings it reads: `WireGuard/WireGuard.hpp`, `OpenVpn/OpenVpnSettings.hpp`,
`Ipsec/IpsecSettings.hpp`, `OpenConnect/OpenConnect.hpp`, `Fortinet/Fortinet.hpp`, `GlobalProtect/GlobalProtect.hpp`, `Ppp/PppSettings.hpp` and `L2tp/L2tp.hpp` under `src/Network/Vpn/`. The properties
dialog shows the common ones on the protocol's tab; the rest go under Advanced.

### What is not supported, and what happens instead

- **OpenVPN:** PKCS #11 and other external keys (`pkcs11-*`, `cryptoapicert`, `management-external-key`) are refused at import, saying
  which. Files a configuration names (`ca`, `cert`, `key`, `pkcs12`, `secret`, `tls-auth`, `tls-crypt`, `auth-user-pass`, `askpass`,
  `crl-verify`, ...) are read at import, relative to the `.ovpn`'s folder, and kept in the profile and the vault; a missing one is an
  error that names it. A later change to the files is not seen until **Import Again...**; that includes `crl-verify DIR dir`, whose
  folder's file names (the revoked serial numbers in decimal, checked against every certificate of the server's chain as OpenVPN's
  `verify_check_crl_dir` does) are read at import. Each `<connection>` keeps its own proxy sign-in (its auth file, or
  `http-proxy-user-pass` for every HTTP proxy), saved in the vault per server (`proxy_password_<n>`) and asked for per proxy when
  missing. `http-proxy` with no auth file is the method `none` as in 2.6: a proxy that asks for a sign-in ends that attempt and the next
  server is tried; `digest` as a method is refused as 2.6 refuses it. `connect-retry-max` is unlimited by default: the tunnel goes
  round its servers with OpenVPN's connect-retry back-off until stopped, and the VPN manager adds no tries of its own before the
  tunnel was first up; `connect-retry-max n` stops after n rounds. `link-mtu` sets the tunnel MTU to it less 2.6's protocol header for
  the profile's cipher (and cannot go with `tun-mtu`); `tun-mtu-extra` (32 for dev tap) bounds the packets taken from the server.
  `tls-cipher` is read as OpenSSL 3 reads a cipher string (keywords such as `HIGH`, `ECDHE`, `AESGCM`, `CHACHA20`, `!`/`-`/`+` rules,
  `@STRENGTH`, `@SECLEVEL=n`, OpenVPN's IANA names), for the suites the TLS has; the security level (1 by default, OpenVPN's legacy
  profile) also filters TLS 1.3 suites and groups. `tls-groups` narrows and orders the groups offered (OpenSSL names, `?` for optional ones):
  X25519 and X448 (RFC 7748), P-256, P-384, P-521, ffdhe2048 to ffdhe8192 (RFC 7919: TLS 1.3 key shares, and in TLS 1.2 the groups a
  DHE suite may use) and the Brainpool curves (`brainpoolP256r1`/`384r1`/`512r1` are RFC 7027's TLS 1.2 code points,
  `brainpoolP256r1tls13`/... RFC 8734's TLS 1.3 ones), with a key share for the first that TLS 1.3 can use; the default is OpenSSL 3's
  list (X25519, P-256, X448, P-521, P-384, ffdhe2048 to ffdhe8192). Groups OpenSSL has and the TLS does not (secp224r1, the binary
  curves, ML-KEM and its hybrids) are left out with a note. `ecdh-curve` is a server option and is left out. In static-key mode the tunnel is up at once, so only
  `ping-restart` moves it to the next server. Scripts (`up`, `down`, ...), `local`/`lport` and unknown options are left out with a
  note. WEB_AUTH/OPEN_URL sign-ins are logged and waited for. TLS 1.0 and 1.1 are not spoken.
  What is spoken as OpenVPN 2.6 does: `compress lz4`/`lz4-v2`/`lzo`/`stub`/`stub-v2` and `comp-lzo` (with adaptive) under 2.6's
  `allow-compression` rules (by default only decompression when the profile compresses, and a server that pushes compression the
  profile does not allow is refused); `fragment` with mssfix following it (each `<connection>` may have its own `fragment`, `mssfix`,
  `tun-mtu`, `link-mtu` and `tun-mtu-extra`); static-key mode (`secret`, CBC ciphers or `none`, packet-id replay protection, OCC); and
  `dev tap`, which stays inside
  the tunnel: a stable locally administered MAC address, ARP and neighbor discovery, and the address from the push or, for
  `server-bridge`, from DHCP over the tunnel. Bridging the tap to a local network interface is not offered: the stack only sees IP
  packets.
- **IKEv2:** redirects (RFC 5685, on unless `redirect` is 0) are followed in IKE_SA_INIT (only with this end's nonce), in IKE_AUTH
  (only after the server's AUTH checks out) and while connected; the new gateway must prove the configured identity, a name is
  looked up over the physical networks, the manager keeps the new server out of the tunnel instead of the old one, and more than 5
  redirects in 5 minutes end the attempt. IPComp (RFC 3173) is off unless `ipcomp` is 1; packets of 90 bytes or more go
  compressed when that makes them smaller. DEFLATE (RFC 2394), LZS (RFC 2395) and LZJH (RFC 3051: the packet method of
  ITU-T V.44, Annex B.1) are offered, in the order `ipcomp_transforms` gives (default `deflate,lzs,lzjh`: the server picks one it
  has, DEFLATE, which strongSwan and Windows use, stays first, and offering the others costs only a notify each). With MOBIKE (RFC 4555, on unless `mobike` is 0, and only if the server supports it) a
  new address or another network moves the SAs with UPDATE_SA_ADDRESSES; without it the tunnel ends as soon as the address changes and
  the manager connects again at once. The server's ADDITIONAL addresses (RFC 4555 3.4) are tried in turn when the current one stops
  answering. EAP-TLS, PEAP and EAP-TTLS run in the TLS peer shared with PPP (`Eap/EapTlsPeer`), and resume TLS sessions (TLS 1.3 tickets,
  TLS 1.2 IDs and tickets) from the manager's in-memory cache, per profile, server, user and trust settings; a failed one is forgotten.
  The server certificate is checked against the profile's CA (or trusted on first use) for `eap_server_name`, which defaults to the
  server's name. Additional key exchanges are listed in `ike` (`ke1_mlkem768-ke2_mlkem1024`, `keN_none` for an optional one) and run
  in IKE_INTERMEDIATE exchanges when the IKE SA is made; rekeys of the IKE SA, and of ESP SAs whose `esp` proposals list them (with a
  group, PFS), run them again in IKE_FOLLOWUP_KE exchanges (RFC 9370 2.2.4), either end starting; a series the server loses
  (STATE_NOT_FOUND) is made again, and three failures in a row close the connection. IKE over TCP (RFC 9329, `tcp` = `no`, `fallback` or `always`, `tcp_port`): with `fallback`, IKE_SA_INIT goes
  over TCP after two unanswered UDP retransmissions, and a MOBIKE address update unanswered over UDP is sent again over TCP (a new
  network or server tries UDP first again); a broken connection is reopened by the client and the SAs kept; no NAT keepalives or IKE
  fragments are sent over TCP. Childless initiation (RFC 6023, `childless` = `auto`, `prefer`, `never` or `force`): against a server that
  announces it, IKE_AUTH sets up only the IKE SA and the first ESP SA follows in a CREATE_CHILD_SA, with PFS when the `esp` proposals
  carry a group (`auto` uses it only then). EAP-TTLS changes an expired MS-CHAPv2 password (MS-CHAP-Error 648) with RADIUS's
  MS-CHAP2-CPW and MS-CHAP-NT-Enc-PW attributes (RFC 2548); RFC 5281 defines no mechanism of its own, so this works with servers that
  pass these attributes on (FreeRADIUS does). PEAP sends no Statement of Health: an SoH request is answered with an Expanded Nak, and a
  mandatory SoH TLV leaves the request unanswered, as Windows 10 and 11 do (the NAP agent that produced SoH was removed with Windows
  Server 2016 and Windows 10; an honest SoH without System Health Agents carries nothing a policy could use, so NPS treats it as the
  Nak). PEAP version 1 (`peap_version` 1, draft-josefsson-pppext-eap-tls-eap-05) is used when the server offers it: whole EAP packets
  inside, the tunneled EAP-Success, keys with "client PEAP encryption" (`peap_v1_label` `eap` for hostapd's "client EAP encryption");
  it has no crypto binding, so `peap_cryptobinding` 1 refuses it. Version 0 is the default (Windows speaks nothing else). `eap_inner`
  `tls` runs EAP-TLS inside PEAP with `cert` (PEAP-TLS); its ISK is the inner MSK's first 32 bytes. ML-KEM as the main key exchange
  (mlkem512/768/1024 in `ike` and `esp`): ML-KEM-768 and ML-KEM-1024 make IKE_SA_INIT too large for a UDP datagram without IP
  fragmentation (the draft's 2.1), which this network stack neither sends nor reassembles, so over UDP they are offered only in rekeys;
  a list with nothing else goes over TCP (`tcp` fallback or always) or is refused. A malformed ML-KEM ciphertext in a rekey deletes the
  IKE SA, as the draft requires. An INTERNAL_IP4_NETMASK is taken as the prefix of the assigned address (Windows servers send the
  subnet's mask there), not as a route. Windows RRAS's split-tunnel routes and DNS suffix come by DHCPINFORM through the tunnel (see
  "Routes and the DNS suffix by DHCPINFORM" below); with traffic selectors that leave out 255.255.255.255 (a narrowed TSr) the
  DHCPINFORM cannot be sent, which is logged, and only the selectors and INTERNAL_IP4_SUBNET give routes, as for a Windows client.
- **L2TP/IPsec:** Curve25519 and Curve448 are refused (Configuration: RFC 8031 defines them for IKEv2 only), and so is ChaCha20-Poly1305 (no IKEv1
  transform); phase 1 is AES-CBC or 3DES only, as IKEv1 defines no AEAD for it. ESP takes AES-GCM with 16, 12 or 8-byte ICVs (RFC 4106,
  offered first by default). Main Modes and Quick Modes the server starts to renew the SAs are answered; the server deletes the old IKE
  SA. A RESPONDER-LIFETIME notify shortens the SA it names. Aggressive Mode, XAUTH and Mode Config are not spoken (L2TP/IPsec servers
  use Main Mode with PPP authentication). MODP-3072 and MODP-4096 are taken (as for IKEv2). The HMAC-SHA-256 ICV is the
  RFC 4868 128 bits; the 96-bit truncation of old Linux kernels ("sha2-truncbug") is not offered.
- **OpenConnect:** the sign-in follows openconnect: the XML (aggregate-auth) forms with every field type, groups (including ASA groups
  that sign in twice and `noaaa` groups), `<authentication-complete/>` and errors; the legacy sign-in (a GET, bare `<auth>` forms
  posted as HTML forms) when the server does not answer the XML one; and HTTP Basic. A SAML single sign-on (sso-v2) opens a browser
  window of its own from VPN Connections at the server's login page, with cookies and storage of its own, and takes the token cookie at
  the final page; without a desktop (or with `sso` 0 to refuse it) the token is asked for, to paste from another browser. The ASA
  multiple-certificate sign-in (a machine and a user certificate) fails with Unsupported, since it needs a second key store; a sign-in
  page meant only for web browsers fails the same way.
- **OpenConnect host scan (Cisco Secure Desktop):** a server that wants the CSD host scan before the sign-in (`<host-scan>`, or the
  legacy `<csd>` elements, of which this end takes the one for the platform it reports) is answered without Cisco's scanner, as
  openconnect's `csd-post.sh` does, but with this computer's real state (`OpenConnect/HostScan.hpp`, `EndpointInfo.hpp`): every cookie
  dropped (as openconnect), the ticket traded for the report's token at `/+CSCOE+/sdesktop/token.xml?ticket=...&stub=0`, the server's
  list of checks from `/CACHE/sdesktop/data.xml`, the report posted to `/+CSCOE+/sdesktop/scan.xml?reusebrowser=1` as `text/xml` with
  that token in the `sdesktop` cookie (answered `TOKEN_SUCCESS`), the wait page looked at once a second with the sign-in's token as
  the cookie while it is a page with `http-equiv="refresh"` (a redirect, an XML document or an empty page ends the wait, anything else
  is an error, as openconnect), and the sign-in started again with the cookie; each auth-reply after it carries `<host-scan-token>`,
  and the `<host-scan>` elements the server keeps sending are ignored. The wire format follows openconnect's `csd-post.sh`, `auth.c`
  and `http.c`, Cisco's DAP endpoint-attribute table and two published server exchanges; `HostScan.cpp`'s header cites the source of
  each part. Still without a public source: how Cisco's own scanner writes a registry entry beyond the `exists`, `type` ("dword" or
  "string") and `value` attributes the DAP table names (the `{}` line, the order, a dword in decimal), the eight lower-case hex digits
  of `crc32`, and any scan.xml status other than `TOKEN_SUCCESS` (taken as a refusal). **What is sent:**
  `endpoint.os.version` "TheoryCraftOS" and `endpoint.os.architecture` (the kernel has no release number, so no service pack),
  `endpoint.policy.location` "Default", `endpoint.device.protection` "none", `endpoint.device.hostname` (the node name, `tcos`), each
  physical adapter's `endpoint.device.MAC` (unless `csd_mac` is 0), and for each check of data.xml whether it is there: a file
  (`endpoint.file[..]`: path, name, exists, and if it exists its time and CRC-32; a Windows path names what Windows programs see, C: being
  `/Windows`, and is matched in any case; a POSIX path what Linux programs see under `/Linux`; another drive, an unknown `%variable%` or
  `..` names nothing here), a registry key or value of the Windows programs' registry (`endpoint.registry[..]`: exists, and a value's
  type and value), a running program (`endpoint.process[..]`). No antivirus, firewall or antispyware product is claimed (there is
  none), nor open ports or a scanner version; a check of another kind, or one that cannot be made, is left out of the report rather
  than guessed. `csd` 0 refuses such servers (Unsupported). If the server refuses the report (a status other than `TOKEN_SUCCESS`),
  its policy turns the computer away (its message), or after the scan it offers nothing but the scan again, the connection fails with
  Authentication and the server's words. Compression is as openconnect: `compression` `stateless` (default) offers LZ4 and LZS on CSTP and DTLS, `all` adds
  deflate on CSTP, `none` offers nothing. The server's AnyConnect profile (`vpn-profile-manifest`), Post-Auth-XML, NBNS, the proxy PAC
  address and Always-On are logged but not acted on.
- **Fortinet:** FortiClient's host check (a `hostcheck` redirect after signing in, or from `/remote/index`) fails with Unsupported,
  saying why: the checks (antivirus and firewall through Windows' Security Center, the portal's custom registry, file and process
  checks) are FortiClient's, and the result it posts to `/remote/hostcheck_validate` (`hostcheck=1000,<Windows version>` and
  `check_virtual_desktop=<MAC addresses>`) is not documented. openfortivpn only replays values copied from a Windows FortiClient
  ([pull request #713](https://github.com/adrienverge/openfortivpn/pull/713), whose author did not know what the first field means),
  openconnect has no host check for Fortinet, and Fortinet's troubleshooting note
  ([community article 194898](https://community.fortinet.com/fortigate-3/troubleshooting-tip-ssl-vpn-host-check-failure-in-fortigate-194898))
  only shows the gateway logging the string as it came. Any value sent would state a result this computer never produced. Single sign-on (`auth` saml)
  opens a browser window from VPN Connections at the server's `/remote/saml/start` and takes SVPNCOOKIE at `/sslvpn/portal.html`, as
  openconnect does; without a desktop the prompter shows that address, and the user pastes the SVPNCOOKIE value or the address the
  browser ended at (`.../remote/saml/auth_id?id=...`), as openfortivpn's `--cookie-on-stdin` does. Every `<split-dns>` rule is kept:
  its domains go to its own servers (see "Split DNS by domain" below), and its servers also stand in for the tunnel's when the
  configuration names none, as openfortivpn does (openconnect only logs the rules). A rule with domains but no server sends them to
  the tunnel's servers; one with no domain is left out (logged). A sign-in step sent to another server - the second factor's form
  posting to another host, or a redirect of the sign-in page there - is followed as openconnect follows a redirect to another host
  (`http.c`, `handle_redirect`): the connection is closed, the first server's cookies are not sent to the second, the second is looked
  up over the physical network and kept out of the tunnel, and its certificate is checked as the first one's was (the profile's CA or
  the system's roots for its own name, the `servercert` pin, else the user confirms its fingerprint, asked anew). The session cookie is
  then the second server's, so the configuration, the tunnel, DTLS and the sign-out go to it. Plain HTTP is never followed. FortiOS
  7.4's sign-in page that sends the browser on with a script (`top.location="..."`) is followed like a redirect, as openconnect does.
  The "tun" tunnel method (`<tunnel-method value="tun"/>`, FortiOS 7.x, offered with "dual stack") is not spoken, and PPP is used,
  which every FortiGate that offers SSL VPN tunnel mode takes: its wire format is not documented anywhere public. openconnect's
  `fortinet.c` only shows the element in a sample configuration and always runs PPP; openfortivpn's maintainers say they have no
  information about it (issue 801), its request to support it is open (issue 1075, "help wanted"), and openconnect issue 575 (dual
  stack offering only "tun" and "websocket") has no description of either. Fortinet removed SSL VPN tunnel mode in FortiOS 7.6.3 (IPsec
  replaces it): such a FortiGate cannot be reached with this protocol at all. DTLS that does not come up
  within the server's client-hello-timeout (at most 10 seconds) falls back to TLS.
- **GlobalProtect:** a SAML sign-in (REDIRECT or POST) opens the same browser window of VPN Connections at the identity provider and
  reads the result from the response the provider posts back to on the VPN server: from its headers (`saml-auth-status`,
  `saml-username`, `prelogin-cookie`, `portal-userauthcookie`, as gp-saml-gui reads them) or from its page (the same names as elements in
  an HTML comment), a header winning over the page, through `web_sign_in_response` (the browser hands over the final response's header
  lines with its source); without a desktop it shows the address and asks for that value, or for the whole `globalprotectcallback:`
  address, to paste. ESP takes AES-128/256-CBC with HMAC-SHA1-96, HMAC-SHA256-128 or HMAC-MD5-96 (RFC 2403; offered as openconnect
  does, `hmac-algo=sha1,md5,sha256`) and AES-GCM, which is used only when the gateway's key carries the 4-byte salt. The ESP probe is
  ICMPv6 to `<gw-address-v6>` when the gateway gives one and the tunnel has an IPv6 address (openconnect's order), else ICMP to
  `<gw-address>`; ESP goes over the family of the gateway's own address. An expired password: when a portal or gateway answers the
  sign-in with its change-password form (`var isChangePasswdForm = 1`, the reason in `changePasswordMsg`), the user is asked for the new
  one twice, the login goes again with `passwd` (the old one), `new-passwd` and `confirm-new-passwd` (the fields of PAN-OS's login page),
  and once the server takes it the vault's saved password is replaced and the gateway after the portal signs in with the new one. This
  is the form PAN-OS's own login page uses (the GlobalProtect client's wire exchange for it is not published, and openconnect does not
  implement it: it only reports `password-expiration-days`); a server that signals expiry some other way ends the sign-in with its message.
  Internal host detection (`internal_host_detection`, on by default): when the portal's `<internal-host-detection>` names an address and a
  host (IPv4, and IPv6 as `ipv6-address`/`ipv6-host` or an `-v6` block), the address is looked up in reverse (a PTR query for
  `d.c.b.a.in-addr.arpa` or the `ip6.arpa` nibble name, over the physical networks only, with split DNS applied to the reverse name), as
  Palo Alto's client does. When the PTR record names exactly that host (case-sensitive, as Palo Alto's knowledge base says; one trailing
  dot is ignored; a case-only difference is logged), the computer is inside and one of the portal's `<internal>` gateways is used, with
  `internal=yes` and this end's physical `client-ip` in the login and `internal=yes` in getconfig; otherwise the external list.
  Inside without a tunnel, the connection's state is **Inside the corporate network** (`VpnState::Inside`, `TunnelState::Inside`): no
  interface, address, route or kill switch, and the padlock is a house. With no internal gateways nothing more is done. With an internal
  gateway that gives no tunnel (a connection type other than `tunnel`), the session is kept as the real client keeps it, for the
  gateway's user identification and HIP checks: no getconfig; `hipreportcheck.esp` (and `hipreport.esp` when asked) carry the physical
  `client-ip` and `client-ipv6`; the check is made again every `hip-report-interval` (a minute early; a lost request is retried after a
  minute). A gateway that no longer knows the session (512, 401 or 403) ends it with a timeout, so the manager signs in again;
  disconnecting sends `logout.esp`. When the network that reaches the portal changes, the connection starts again and looks again where
  the computer is. A kill switch is not held after an inside session ends, since nothing went through a VPN. The HIP report describes
  this computer as it is, with no security products; with `hip_report` 0 none is sent and the gateway may limit the connection.
- **PPP (PPTP, SSTP, L2TP):** an expired MS-CHAPv2 password (E=648 with R=1) is changed in place (RFC 2759 7, also inside
  EAP-MSCHAPv2): the user is asked for the new one twice, and a saved password is replaced in the vault once the server takes it; a
  server that says R=0 ends the attempt with the error. MPPC compression (RFC 2118, `mppc`, off by default) runs only together with
  MPPE: an MPPC-only offer is answered with a Nak that asks for encryption. In stateful MPPE a lost flushed frame cannot be recovered
  (the receiver cannot count the key changes it missed, as with Windows and Linux); a flushed frame right after a loss is taken at once.
- **PPP's EAP-TLS and PEAP** (`ppp_auth` `eap-tls`, `peap`; Windows RRAS/NPS "Smart card or other certificate" and "Protected EAP"):
  EAP-TLS follows RFC 5216 with TLS 1.2 and RFC 9190 with TLS 1.3 (the exporter's keys, the protected success indication, without which
  an EAP-Success is refused); PEAP is PEAPv0 as [MS-PEAP] gives it, with EAP-MSCHAPv2 (default), EAP-GTC or EAP-TLS inside (`eap_inner`
  mschapv2, gtc or tls; GTC only inside PEAP, never in the clear): the Result and Cryptobinding TLVs (the
  Compound MAC over the start packet's Outer TLVs, the IPMK/CMK chain from the inner method's keys, the session key from the CSK), the
  Capabilities request answered, Statement of Health declined with a Nak, an expired password changed in place as outside PEAP. PEAP
  with TLS 1.3 takes its keys as RFC 9427 says. `peap_crypto_binding` `require` refuses a server without crypto binding (Windows'
  "Require Cryptobinding"); by default it is used when the server sends it. The EAP server's certificate is checked against `ca` if
  set (nothing else then: for SSTP that one authority must vouch for both the HTTPS and the NPS certificate), else the system's roots,
  else the user is asked about its fingerprint; it must name `eap_server_name` (default: the server's host name; set it when the server
  is given by address, `*` for any name). The certificate for EAP-TLS is the profile's `cert` with the `private_key` secret; L2TP
  uses the same one for IPsec and for EAP-TLS, as there is one per profile. MPPE's master keys and SSTP's HLAK come from the MSK
  ([MS-SSTP] 3.2.5.2.2, RFC 3079 4, [MS-PEAP] 3.1.5.7). PEAPv1 (`peap_version` 1, `peap_v1_label`) as for IKEv2. PEAP fast reconnect
  (a Result before any inner method) is answered with a failure Result ([MS-PEAP] 3.2.5.4.7); Statement of Health is declined as for
  IKEv2 (see there). The EAP-TLS/PEAP client (`Eap/EapTlsPeer.hpp`, `eap::TlsPeer`) does not depend on PPP: it takes the EAP
  method's data, the server-certificate check (`IServerCheck`) and the inner method (`IInnerMethod`) from its user.
- **Several tunnel addresses:** every address the server assigns (or a WireGuard configuration lists) is the tunnel's: the first of each
  IP version is the tunnel adapter's primary address, up to 8 more of each version go beside it (`TunnelAddresses::add_address`,
  applied by `VpnManager` with `INetworkStack::add_address`, shown in VPN Connections and in the log). The adapter answers ARP and neighbor
  solicitations for each and takes packets to each; destinations on any of their subnets go through the tunnel. WireGuard takes every
  `Address` line (a profile with more than 9 of one version is refused, not cut short), IKEv2 every INTERNAL_IP4_ADDRESS and
  INTERNAL_IP6_ADDRESS (the one INTERNAL_IP4_NETMASK applies to each IPv4 one), GlobalProtect every `ip-address`/`ip-address-v6` of the
  getconfig answer. OpenVPN (`ifconfig`, `ifconfig-ipv6`), AnyConnect (`X-CSTP-Address`, `X-CSTP-Address-IP6`), Fortinet and the PPP
  protocols assign one address of each version by their protocols' design.

## Options (every protocol)

The common settings are in `network::vpn::keys` (`src/Network/Vpn/VpnSettings.hpp`):

- `full_tunnel`: all traffic through the VPN, or only `routes` and the routes the server pushes (split tunnel). Unset, the server decides.
- `routes`, `excluded_routes`: address ranges, one per line.
- `allow_lan`: the local network stays reachable during a full tunnel (default on).
- `kill_switch`: after the connection was up, nothing leaves the computer while it is down except the reconnection itself.
- `reconnect` (default on), `auto_connect` (connect at start-up; the last connection used is chosen first).
- `dns`, `dns_domains`, `ignore_server_dns`, `ignore_server_routes`, `mtu`.
- `dhcp_inform` (IKEv2, SSTP, PPTP, L2TP; default on): ask the server for routes, DNS servers and the DNS suffix with a DHCPINFORM through
  the tunnel once connected, as Windows does (below).

### Routes and the DNS suffix by DHCPINFORM

Neither IPCP nor IKEv2's configuration payload carries the split-tunnel routes and the DNS suffix that Windows servers keep in DHCP.
Windows' VPN client asks for them after every connection (IKEv2, SSTP, PPTP, L2TP; split tunnel or not): it sends a DHCPINFORM
(RFC 2131 3.4) from its tunnel address to 255.255.255.255 through the tunnel, RRAS's DHCP Relay Agent on its Internal interface passes it
to a DHCP server, and the DHCPACK comes back through the tunnel (Microsoft's "Determining Routing for VPN Remote Access Clients" and
KB 232703; strongSwan's "Windows Clients" page: Windows "sends a DHCPINFORM request upon connecting and adds routes supplied in option
249"). `VpnManager` does the same (`Vpn/DhcpInform.hpp`, its messages built and read by `Network/Dhcp/DhcpMessage.hpp`, which the
network stack's DHCP client shares):

- The DHCPINFORM carries what Windows' carries: htype 8 and the RAS adapter's hardware address 00:53:45:00:00:00, ciaddr the tunnel
  address, option 61 (08 and that address), option 12 (the computer's name), option 60 "MSFT 5.0" ([MS-DHCPE] 3.1.4.1), and option 55 with 6, 44, 43, 1, 249, 15 (the
  RAS client's order), 121 (Windows Vista and later ask for both 121 and 249), 33 and 119. It is retransmitted after 4, 8, 16, 32 and
  64 seconds, each a second either way (RFC 2131 4.1); after the fifth wait it gives up.
- From the DHCPACK: the routes of option 121 or 249, from whichever comes last when both do (what Windows Vista and later do,
  [MS-DHCPE] 3.1.5.2 and appendix note 31). An invalid or cut-short 121 or 249 discards the whole message, as [MS-DHCPE] requires, and
  the client goes on waiting. With classless routes the Router option and the classful Static Routes option 33 are ignored (RFC 3442);
  without them option 33's routes are used (class A, B or C mask; a destination with host bits set is a host route). A route of length
  0 makes the connection a full tunnel. Every route goes through the tunnel whatever its router (the server is the only next hop).
- Option 6's DNS servers replace the IPv4 ones IPCP or IKEv2 gave (KB 232703: "DNS and WINS addresses that are received by using
  DHCPInform override" the server's); IPv6 ones stay. Option 15 (Windows' DHCP server ends it with a NUL, which is dropped) becomes the
  connection's DNS suffix, the tunnel's own domains follow, then option 119's search list (RFC 3397, with name compression).
- The routes and names join the tunnel's own while the connection stays up: the manager applies the merged addresses again (the tunnel
  interface's configuration, the resolver's servers and domains, `NetworkStackSet::set_tunnel_routing`, all on the VPN thread, the
  routing table published to the stacks' threads as before), keeping the connection's time and state. They count as the server's:
  `ignore_server_routes` and `ignore_server_dns` leave them out, and with `full_tunnel` unset, server routes without a default make the
  connection a split tunnel, as the tunnel's own do.
- No answer: the connection keeps what the tunnel was given, and the log says so. Nothing is assumed. A reply to this transaction that
  is not a valid DHCPACK is logged and left out; DHCP replies never reach the tunnel's network stack. A new connection, or a new IPv4
  address while up, asks again.
- Windows applies the routes whatever "use default gateway" says (strongSwan: "you can't ignore DHCP routes in Windows"); here
  `dhcp_inform` 0 turns the exchange off, and `ignore_server_routes` keeps the routes out while the DNS settings still come. Other
  protocols do not send it: their servers are not made for Windows' client.

### Split DNS by domain

A tunnel may give DNS servers for particular domains (`TunnelAddresses::dns_rules`: a list of domains and the servers for them; up to 8
rules of up to 4 servers). Fortinet fills them from `<split-dns>`; AnyConnect's split-DNS, IKEv2's INTERNAL_DNS_DOMAIN (RFC 8598, whose
domains go to the configuration's DNS servers and so are carried as the tunnel's domains) and GlobalProtect can fill them the same
way. `VpnManager` puts the rules in force on the tunnel's stack (`DnsResolver::set_domain_servers`, a `DnsServerRules` table published
to readers through RCU, `src/Network/Dns/DnsServerRules.hpp`) and adds their domains to the names resolved inside the tunnel. A name
then goes to the servers of the longest domain it is, or is under ("a.lab.corp.example" to the rule of "lab.corp.example" before that
of "corp.example"), tried in turn, one per attempt, with an answer from any of them taken; a name no rule covers goes to the tunnel's
own server, or, in a split tunnel, to the local network's. Cached answers are dropped when the rules change. `ignore_server_dns`
drops the rules with the rest of the server's DNS; the profile's `dns` replaces only the tunnel's own servers.

Reverse lookups (PTR, `IDnsResolver::query_ptr`, `NetworkStackSet::resolve_address`) are routed the same way by their reverse name
(`d.c.b.a.in-addr.arpa` or the 32-nibble `ip6.arpa` name, `dns::reverse_lookup_name`; a v4-mapped IPv6 address is looked up as IPv4):
a rule for `16.172.in-addr.arpa` sends the reverse lookups of 172.16.0.0/16 to its servers. The answer follows CNAMEs (RFC 2317
classless delegation) and is cached for the smallest TTL along the chain; NXDOMAIN and NODATA are cached too and told apart, so that
Windows' `getnameinfo`/`GetNameInfoW`/`gethostbyaddr` (ws2_32, through NtSocketControl 20) return `WSAHOST_NOT_FOUND` or
`WSANO_DATA` as Windows does. A PTR target that cannot be a host name (an empty label, a space, a control or non-ASCII byte) is passed over.

## How it is built

- `VpnManager` runs one connection on a thread of its own: it resolves the server, picks the physical network stack to reach it,
  creates the protocol's tunnel (`IVpnTunnel`, made by `VpnTunnelFactory`), and installs a `TunnelInterface` as a network stack of the
  `NetworkStackSet`. The routing rule (`PhysicalRoute.cpp`) sends traffic to the tunnel or around it as the options say, and holds it
  back while the kill switch is on.
- `VpnProfiles` keeps the connections in `/AppStore/Vpn/profiles.db` (`filesystem::layout::kVpnDatabase`), and their secrets in a vault
  encrypted with a key derived from the master password. Secrets are never settings and never leave the vault except to the tunnel.
- `VpnService` puts the store, the known server keys (`HostTrust`) and the manager together, and is what the desktop sees through the
  light `IVpnControl` interface (`VpnControl.hpp`), which has no kernel dependencies.
- `desktop::VpnConnections` is the window, the padlock's menu, and the `IVpnPrompter` that answers the VPN thread's questions: the thread
  posts a question and waits; the desktop's tick shows the dialog and sends the answer back.

## Tests

- `VpnCoreTest`, `VpnManagerTest`, `VpnManagerThreadTest`: the core, the store and vault, the manager and routing. `VpnCoreTest` checks
  the DHCPINFORM against Windows' fields and the retransmission times and reads DHCPACKs (121 against 249, invalid 249, option 33, cut
  and bit-flipped answers); `VpnManagerTest` its routes, DNS and suffix applied while up and traffic following them, retransmissions,
  no answer, the setting off and other protocols, on one thread and (`VpnManagerThreadTest`) on the manager's own.
- `NetworkTest`: the DHCP message readers (`DhcpMessage.hpp`): RFC 3442's routes, option 33, RFC 3397's names with compression,
  RFC 3396 long options and option overload, each with every truncation and with bit flips.
- `DnsSplitTest`: split DNS by domain - the rules' table (with truncated and bit-flipped domains), the resolver sending each name to its
  rule's servers over a test network, and readers on several threads while the rules change (built with ASan and with ThreadSanitizer).
- One test per protocol against a test server written in the test from the specifications: `VpnWireGuardTest`, `VpnOpenVpnTest`,
  `VpnIkev2Test` (IKEv2 and the IKEv1 channel under L2TP), `VpnPppTest` (PPTP, SSTP, L2TP), `VpnOpenConnectTest`, `VpnFortinetTest` (which also runs its tunnel under `VpnManager`),
  (`VpnIkev2Test` and `VpnPppTest` also run IKEv2, SSTP, PPTP and L2TP under `VpnManager` against servers whose DHCP relay answers the
  DHCPINFORM, `tests/VpnDhcpServer.hpp`, as RRAS does),
  `VpnGlobalProtectTest`. Each also checks its
  parsers with every truncation and bit flip, and its crypto against RFC vectors or OpenSSL.
- `tests/vpn_qemu.sh`: boots a `TCOS_VPN_SELFTEST` build in QEMU, imports a WireGuard configuration through VPN Connections, connects to
  `WireGuardTestServer` on the host, sends an echo through the tunnel with the padlock closed, and disconnects.
- `UiGuideTest` (`tests/UiGuide/Vpn.inc`): the padlock, its menu, the window and the question bridge against the interface guidelines.
