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

// The profile settings of the IPsec protocols: IKEv2 (VpnProtocol::Ikev2) and the IPsec half of L2TP/IPsec (VpnProtocol::L2tpIpsec).
// Besides these, both read the common keys (VpnSettings.hpp): user (IKEv2 EAP), auth, ca, cert, remote_id, mtu; and the secrets password
// (EAP-MSCHAPv2), psk (pre-shared key: text, or "0x" + hex, or "0s" + base64), private_key (PEM, with cert; also EAP-TLS) and key_password
// (for an encrypted private_key).
//
//   auth                IKEv2: "eap-mschapv2" (also "eap"), "psk", "certificate" (also "pubkey", "cert"), "eap-tls" (the certificate and
//                       key in `cert` and private_key, presented inside EAP with TLS 1.2 or 1.3, RFC 5216 / RFC 9190), "eap-peap"
//                       (PEAP version 0, [MS-PEAP]: TLS, then `eap_inner` with `user` and password inside it), "eap-ttls" (EAP-TTLS
//                       version 0, RFC 5281: TLS, then `eap_inner`), "eap-gtc" (RFC 3748 5.6: the password, then whatever the server
//                       asks), "eap-md5" (RFC 3748 5.4: never chosen otherwise, as it proves nothing about the server). EAP-GTC and
//                       EAP-MD5 make no keys: the last AUTH payloads use the IKE keys (RFC 7296 2.16). Default: certificate when `cert`
//                       is set, else eap-mschapv2 when `user` is set, else psk.
//                       L2TP/IPsec: "psk" or "certificate"; default: certificate when `cert` is set, else psk.
//   local_id            this end's identity (IDi), strongSwan syntax: an address, "@fqdn", "user@host", "C=.., O=.., CN=.." or "@#hex".
//                       Default: the certificate's subject with certificate authentication, else this end's IP address.
//   remote_id           (common) the identity the server must show; also the name its certificate must carry. Default: the server's
//                       host name (or address), which the certificate is checked against; the IDr itself is then not checked.
//   eap_identity        the EAP identity (default: `user`; for EAP-TLS without a user, the certificate's common name).
//   eap_inner           the method inside the tunnel: PEAP "mschapv2" (default), "gtc" or "tls" (EAP-TLS with `cert` and private_key:
//                       Windows' "Smart card or other certificate" inside PEAP); EAP-TTLS "mschapv2" (default) or "pap".
//   peap_version        the highest PEAP version spoken: "0" (default: [MS-PEAP], what Windows and FreeRADIUS speak) or "1"
//                       (draft-josefsson-pppext-eap-tls-eap-05: whole EAP packets inside, a tunneled EAP-Success, no crypto binding),
//                       used when the server offers it.
//   peap_v1_label       PEAPv1's key label: "peap" (default: "client PEAP encryption", as the draft says) or "eap" ("client EAP
//                       encryption", which hostapd's servers use).
//   eap_anonymous_identity  PEAP / EAP-TTLS: the identity sent outside the tunnel ("anonymous@example.com"); the real one
//                       (eap_identity) goes inside. Default: eap_identity.
//   peap_cryptobinding  "1": refuse a PEAP server that sends no cryptobinding TLV (default "0": it is used when the server sends one).
//   eap_server_name     EAP-TLS, PEAP, EAP-TTLS: the name the EAP server's TLS certificate must carry when it is not the certificate the IKE server
//                       showed (default: the IKE server's name, as for remote_id).
//   mobike              "1" (default): MOBIKE (RFC 4555) when the server supports it: the connection survives a change of this end's
//                       address or network (UPDATE_SA_ADDRESSES); IKE moves to the NAT-T port after IKE_SA_INIT.
//   ipcomp              "1": IP payload compression (IPComp, RFC 3173) when the server agrees: packets of 90 bytes or more that the agreed
//                       method makes smaller go compressed inside ESP (default "0": compression rarely helps encrypted traffic, which is
//                       mostly compressed already, and costs time on every packet).
//   ipcomp_transforms   the methods offered, best first: "deflate" (RFC 2394), "lzs" (RFC 2395, what Cisco devices speak), "lzjh"
//                       (RFC 3051, ITU-T V.44's packet method). Default "deflate,lzs,lzjh": the server picks one it has, so offering
//                       one more costs only a notify (strongSwan and Windows take only DEFLATE, which stays first).
//   redirect            "1" (default): follow the server's redirects to another gateway (RFC 5685), in IKE_SA_INIT (checked against
//                       this end's nonce), in IKE_AUTH (after the server's AUTH is verified) and while connected. The new gateway must
//                       prove the same identity as the configured one; at most 5 redirects in 5 minutes.
//   ike                 IKE proposals, strongSwan syntax ("aes256gcm16-prfsha384-ecp384,aes256-sha256-modp2048"). Default IKEv2: AES-GCM
//                       256/128 and ChaCha20-Poly1305 with PRF SHA-256/384/512, and AES-CBC 256/128 with SHA-256/384/512/1; groups ECP-256,
//                       ECP-384, Curve25519, MODP-2048. Default IKEv1: AES-256/AES-128/3DES with SHA-256/SHA-1, MODP-2048/MODP-1024.
//                       Groups: modp1024 modp1536 modp2048 modp3072 modp4096 ecp256 ecp384 ecp521, curve25519 and curve448 (IKEv2 only; x25519 and x448 are the same), and for
//                       IKEv2 mlkem512 mlkem768 mlkem1024: ML-KEM as the main key exchange (draft-ietf-ipsecme-ikev2-mlkem), in
//                       IKE_SA_INIT and the rekeys (CREATE_CHILD_SA). Over UDP, ML-KEM-768 and ML-KEM-1024 are left out of IKE_SA_INIT
//                       (the draft's 2.1: too large without IP fragmentation, which this end does not do; IKE fragmentation does not
//                       cover IKE_SA_INIT) and offered in the rekeys only; a list with nothing else goes over TCP (tcp fallback or
//                       always) or is refused. In `esp`, an ML-KEM name is the PFS key exchange of ESP rekeys.
//                       IKEv2 additional key exchanges (RFC 9370), for a key that a quantum computer breaking the group cannot
//                       recover: "ke1_<method>" .. "ke7_<method>" in a proposal, the method mlkem512, mlkem768, mlkem1024 (ML-KEM,
//                       FIPS 203, as draft-ietf-ipsecme-ikev2-mlkem uses it) or a group above, several per number to let the server
//                       choose, and "keN_none" to make one optional: "aes256gcm16-prfsha384-ecp384-ke1_mlkem768-ke2_mlkem1024-ke2_none".
//                       They run in IKE_INTERMEDIATE exchanges (RFC 9242) after IKE_SA_INIT, each one renewing the IKE keys, and both
//                       AUTH payloads cover them. A server that chooses NONE, or does not know them, is taken only when every one it
//                       left out was optional (such a proposal is also offered without them). A rekey offers them again and runs the
//                       ones chosen in IKE_FOLLOWUP_KE exchanges (RFC 9370 2.2.4). ESP proposals take them too, with a group (PFS),
//                       for ESP rekeys; the ESP SA of IKE_AUTH comes from the IKE SA's keys and goes without them.
//   esp                 ESP proposals ("aes256gcm16", "aes128-sha1-modp2048"; a group there turns on PFS for rekeying). Default IKEv2:
//                       AES-GCM 256/128, ChaCha20-Poly1305, AES-CBC 256/128 with SHA-256/1/384/512, no PFS, no ESN. Default IKEv1:
//                       AES-GCM 256/128 (RFC 4106), then AES-256/AES-128/3DES with SHA-1/SHA-256, no PFS. IKEv1 also takes AES-GCM with
//                       a 12 or 8-byte ICV ("aes256gcm12", "aes128gcm8"); ChaCha20-Poly1305 has no IKEv1 transform.
//   force_encap         "1": UDP-encapsulate ESP (port 4500) even without a NAT (default "0").
//   nat_t_port          the server's NAT-T port (default 4500).
//   tcp                 IKEv2 over TCP (RFC 9329): "no" (default), "fallback" (when IKE_SA_INIT or a MOBIKE address update gets no
//                       answer over UDP after two retransmissions, the same goes over TCP; a new network or server is tried over UDP
//                       first again), or "always". Only for servers set up for it (strongSwan, Windows does not).
//   tcp_port            the server's TCP port for it (default 4500).
//   childless           IKEv2 childless initiation (RFC 6023): IKE_AUTH sets up only the IKE SA and the ESP SA follows in a
//                       CREATE_CHILD_SA, which can carry its own key exchange (PFS from the first ESP SA). "auto" (default: when the
//                       server announces it and the ESP proposals ask for PFS), "prefer" (whenever the server announces it), "never",
//                       or "force" (fail against a server that does not announce it).
//   nat_keepalive       seconds between NAT keepalives while behind a NAT (default 20; 0: none).
//   dpd_delay           seconds of silence from the server before a liveness check (default 30; 0: no checks).
//   dpd_timeout         seconds an unanswered request (liveness, rekey) may wait before the server counts as gone (default 150).
//   retransmit_timeout  milliseconds before the first retransmission of a handshake message (default 2000, doubled each time).
//   retransmit_tries    retransmissions of a handshake message before giving up (default 5).
//   ike_rekey_time      seconds before the IKE SA is rekeyed (IKEv2, default 14400; 0: never). L2TP/IPsec: phase 1 lifetime
//                       proposed (default 28800), renewed at 90 % of it.
//   esp_rekey_time      seconds before the ESP SA is rekeyed (default 3600; 0: never; also renewed before its sequence numbers run out).
//                       L2TP/IPsec: the phase 2 lifetime proposed, renewed at 90 %.
//   replay_window       anti-replay window in packets (default 128; 0: off; at most 1024).
//   fragmentation       "1" (default): IKE fragmentation (RFC 7383) when the server supports it.
//   fragment_size       the largest IKE datagram as an IP packet, in bytes (default 1280).
//   request_ipv6        "1" (default): IKEv2 asks the server for an IPv6 address and DNS server too.
//   rsa_pss             "1": sign with RSASSA-PSS rather than PKCS #1 v1.5 when the server takes RFC 7427 signatures (default "0").
namespace network::vpn::ipsec::keys {
constexpr const char* kLocalId = "local_id";
constexpr const char* kEapIdentity = "eap_identity";
constexpr const char* kEapServerName = "eap_server_name";
constexpr const char* kEapInner = "eap_inner";
constexpr const char* kEapAnonymousIdentity = "eap_anonymous_identity";
constexpr const char* kPeapCryptobinding = "peap_cryptobinding";
constexpr const char* kPeapVersion = "peap_version";
constexpr const char* kPeapV1Label = "peap_v1_label";
constexpr const char* kMobike = "mobike";
constexpr const char* kIpcomp = "ipcomp";
constexpr const char* kIpcompTransforms = "ipcomp_transforms";
constexpr const char* kRedirect = "redirect";
constexpr const char* kIke = "ike";
constexpr const char* kEsp = "esp";
constexpr const char* kForceEncap = "force_encap";
constexpr const char* kNatTPort = "nat_t_port";
constexpr const char* kTcp = "tcp";
constexpr const char* kChildless = "childless";
constexpr const char* kTcpPort = "tcp_port";
constexpr const char* kNatKeepalive = "nat_keepalive";
constexpr const char* kDpdDelay = "dpd_delay";
constexpr const char* kDpdTimeout = "dpd_timeout";
constexpr const char* kRetransmitTimeout = "retransmit_timeout";
constexpr const char* kRetransmitTries = "retransmit_tries";
constexpr const char* kIkeRekeyTime = "ike_rekey_time";
constexpr const char* kEspRekeyTime = "esp_rekey_time";
constexpr const char* kReplayWindow = "replay_window";
constexpr const char* kFragmentation = "fragmentation";
constexpr const char* kFragmentSize = "fragment_size";
constexpr const char* kRequestIpv6 = "request_ipv6";
constexpr const char* kRsaPss = "rsa_pss";
}  // namespace network::vpn::ipsec::keys
