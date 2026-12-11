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

// The server end of a PPP link for the PPTP, SSTP and L2TP tests: an authenticator (PAP, CHAP-MD5, MS-CHAPv2, EAP-MSCHAPv2, EAP-MD5), an
// IPCP server assigning an address and DNS servers, IPV6CP with a router advertisement, and CCP with MPPE. Written for the tests from the
// RFCs (1661, 1334, 1994, 2759, 3079, 3078, 1332, 1877, 5072, 4861, 8106, 3748, draft-kamath-pppext-eap-mschapv2), not with the client's
// code: its MS-CHAPv2 and MPPE arithmetic are its own (on the crypto primitives only), so that the two ends check each other. Simple where
// a server may be simple: it sends its Configure-Requests until they are acknowledged and answers each of the client's.
#pragma once
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Crypto/Rc4.hpp"
#include "Media/Mppc.hpp"
#include "VpnDhcpServer.hpp"

namespace vpntest {

inline std::vector<uint8_t> utf16le(const std::string& s) {
  std::vector<uint8_t> out;
  for (unsigned char c : s) {
    out.push_back(c);
    out.push_back(0);
  }
  return out;
}

// RFC 2759 8, worked out here independently of src/Network/Vpn/MsChapV2.cpp.
struct MsChapServerMath {
  static void sha1(std::initializer_list<std::pair<const void*, size_t>> parts, uint8_t out[20]) {
    crypto::Hasher h(crypto::HashKind::Sha1);
    for (auto& p : parts) h.update(ConstByteView(static_cast<const uint8_t*>(p.first), p.second));
    h.finish(out);
  }
  static void nt_hash(const std::string& password, uint8_t out[16]) {
    auto u = utf16le(password);
    crypto::md4(ConstByteView(u.data(), u.size()), out);
  }
  static void challenge_hash(const uint8_t peer[16], const uint8_t auth[16], const std::string& user, uint8_t out[8]) {
    std::string name = user;
    auto slash = name.rfind('\\');
    if (slash != std::string::npos) name = name.substr(slash + 1);
    uint8_t d[20];
    sha1({{peer, 16}, {auth, 16}, {name.data(), name.size()}}, d);
    memcpy(out, d, 8);
  }
  static void des_encrypt(const uint8_t clear[8], const uint8_t key7[7], uint8_t out[8]) {
    uint8_t k[8];
    k[0] = key7[0];
    for (int i = 1; i < 7; ++i) k[i] = static_cast<uint8_t>((key7[i - 1] << (8 - i)) | (key7[i] >> i));
    k[7] = static_cast<uint8_t>(key7[6] << 1);
    crypto::Des des;
    des.set_key(k);
    des.encrypt_block(clear, out);
  }
  static void nt_response(const uint8_t auth[16], const uint8_t peer[16], const std::string& user, const std::string& password, uint8_t out[24]) {
    uint8_t ch[8], hash[21] = {};
    challenge_hash(peer, auth, user, ch);
    nt_hash(password, hash);
    des_encrypt(ch, hash, out);
    des_encrypt(ch, hash + 7, out + 8);
    des_encrypt(ch, hash + 14, out + 16);
  }
  static std::string authenticator_response(const std::string& password, const uint8_t nt[24], const uint8_t peer[16], const uint8_t auth[16], const std::string& user) {
    static const char m1[] = "Magic server to client signing constant";
    static const char m2[] = "Pad to make it do more than one iteration";
    uint8_t hash[16], hh[16], d[20], ch[8];
    nt_hash(password, hash);
    crypto::md4(ConstByteView(hash, 16), hh);
    sha1({{hh, 16}, {nt, 24}, {m1, 39}}, d);
    challenge_hash(peer, auth, user, ch);
    uint8_t d2[20];
    sha1({{d, 20}, {ch, 8}, {m2, 41}}, d2);
    std::string s = "S=";
    static const char* x = "0123456789ABCDEF";
    for (uint8_t b : d2) {
      s += x[b >> 4];
      s += x[b & 15];
    }
    return s;
  }
  // RFC 3079 3.4: the master key and a start key, as the server sees them.
  static void master(const std::string& password, const uint8_t nt[24], uint8_t out[16]) {
    static const char magic[] = "This is the MPPE Master Key";
    uint8_t hash[16], hh[16], d[20];
    nt_hash(password, hash);
    crypto::md4(ConstByteView(hash, 16), hh);
    sha1({{hh, 16}, {nt, 24}, {magic, 27}}, d);
    memcpy(out, d, 16);
  }
  static void start_key(const uint8_t master[16], bool send, bool server, uint8_t* out, size_t length) {
    static const char m2[] = "On the client side, this is the send key; on the server side, it is the receive key.";
    static const char m3[] = "On the client side, this is the receive key; on the server side, it is the send key.";
    uint8_t pad1[40] = {}, pad2[40];
    memset(pad2, 0xF2, 40);
    const char* s = send ? (server ? m3 : m2) : (server ? m2 : m3);
    uint8_t d[20];
    sha1({{master, 16}, {pad1, 40}, {s, 84}, {pad2, 40}}, d);
    memcpy(out, d, length);
  }
};

// MPPE (RFC 3078) as the server does it: one direction.
struct TestMppe {
  uint8_t master[16] = {}, session[16] = {};
  size_t key_length = 16;
  int bits = 128;
  bool stateful = false;
  uint16_t count = 0xFFF;
  bool flush = false, discard = false;
  crypto::Rc4 rc4;
  bool on = false;
  int rekeys = 0;
  void new_key(bool initial) {
    static const uint8_t pad1[40] = {};
    uint8_t pad2[40];
    memset(pad2, 0xF2, 40);
    uint8_t d[20];
    MsChapServerMath::sha1({{master, key_length}, {pad1, 40}, {session, key_length}, {pad2, 40}}, d);
    if (initial) {
      memcpy(session, d, key_length);
    } else {
      crypto::Rc4 r;
      (void)r.set_key(ConstByteView(d, key_length));
      (void)r.apply(ConstByteView(d, key_length), ByteView(session, key_length));
      ++rekeys;
    }
    if (bits == 40) session[0] = 0xD1, session[1] = 0x26, session[2] = 0x9E;
    if (bits == 56) session[0] = 0xD1;
    (void)rc4.set_key(ConstByteView(session, key_length));
  }
  void start(const uint8_t* key, int key_bits, bool is_stateful) {
    bits = key_bits;
    key_length = bits == 128 ? 16 : 8;
    memcpy(master, key, key_length);
    memcpy(session, key, key_length);
    stateful = is_stateful;
    count = 0xFFF;
    new_key(true);
    on = true;
  }
  // Returns the header and ciphertext of protocol + payload.
  std::vector<uint8_t> encrypt(uint16_t protocol, const uint8_t* p, size_t n) {
    count = (count + 1) & 0xFFF;
    uint8_t flags = 0x10;
    if (!stateful || (count & 0xFF) == 0xFF || flush) {
      new_key(false);
      flags |= 0x80;
      flush = false;
    }
    std::vector<uint8_t> out = {static_cast<uint8_t>(flags | (count >> 8)), static_cast<uint8_t>(count), static_cast<uint8_t>(protocol >> 8), static_cast<uint8_t>(protocol)};
    out.insert(out.end(), p, p + n);
    rc4.apply(ByteView(out.data() + 2, out.size() - 2));
    return out;
  }
  // With MPPC: the next count, flushed (a new key) when MPPE wants it or `want_flush`; returns whether it is.
  bool begin(bool want_flush, uint8_t* header) {
    count = (count + 1) & 0xFFF;
    const bool flushed = !stateful || (count & 0xFF) == 0xFF || flush || want_flush;
    if (flushed) new_key(false), flush = false;
    header[0] = static_cast<uint8_t>(0x10 | (flushed ? 0x80 : 0) | (count >> 8));
    header[1] = static_cast<uint8_t>(count);
    return flushed;
  }
  // False if dropped; `lost` set when a stateful receiver needs a Reset-Request. `raw`: everything after the header into `out`.
  bool decrypt(const uint8_t* p, size_t n, uint16_t* protocol, std::vector<uint8_t>* out, bool* lost, bool raw = false) {
    *lost = false;
    if (n < 4) return false;
    const bool flushed = p[0] & 0x80;
    const uint16_t c = static_cast<uint16_t>(((p[0] & 0x0F) << 8) | p[1]);
    if (!(p[0] & 0x10)) return false;
    if (!stateful) {
      uint16_t ahead = (c - count) & 0xFFF;
      if (ahead == 0 || ahead > 0x800 || !flushed) return false;
      while (count != c) {
        new_key(false);
        count = (count + 1) & 0xFFF;
      }
    } else {
      if (!discard) {
        count = (count + 1) & 0xFFF;
        if (c != count && !flushed) {
          discard = true;
          *lost = true;
          return false;
        }
        if (c != count) discard = true;   // (a flushed frame right after a loss: in step at once, as the engine does it)
      }
      if (discard) {
        if (!flushed) return false;
        while ((c & ~0xFF) != (count & ~0xFF)) {
          new_key(false);
          count = (count + 256) & 0xFFF;
        }
        discard = false;
        count = c;
      }
      if (flushed) new_key(false);
    }
    std::vector<uint8_t> plain(p + 2, p + n);
    rc4.apply(ByteView(plain.data(), plain.size()));
    if (raw) {
      *out = plain;
      return true;
    }
    if (plain[0] & 1) {
      *protocol = plain[0];
      out->assign(plain.begin() + 1, plain.end());
    } else {
      *protocol = static_cast<uint16_t>((plain[0] << 8) | plain[1]);
      out->assign(plain.begin() + 2, plain.end());
    }
    return true;
  }
};

struct PppPeer {
  enum class Auth { None, Pap, Chap, MsChapV2, EapMsChapV2, EapMd5, EapTls, Peap };
  // EAP-TLS and PEAP (Auth::EapTls, Auth::Peap): the server's side of the method (VpnEapServer.hpp), started after the Identity.
  struct EapMethod {
    virtual ~EapMethod() = default;
    virtual void start(PppPeer& peer) = 0;
    virtual void response(PppPeer& peer, uint8_t id, const std::vector<uint8_t>& data) = 0;
  };
  EapMethod* eap_method = nullptr;
  std::vector<uint8_t> eap_msk;            // the MSK the method made (MPPE's keys, SSTP's HLAK)
  std::vector<uint8_t> eap_last_request;   // sent again when the client does not answer
  bool tls_method() const { return auth == Auth::EapTls || auth == Auth::Peap; }
  void eap_request(const std::vector<uint8_t>& d) {
    eap_last_request = d;
    control(0xC227, 1, ++auth_id, d);
    auth_retry = now + 3000;
  }
  void eap_end(bool success) {
    auth_retry = 0;
    control(0xC227, success ? 3 : 4, auth_id, {});
    if (success) auth_done();
    else auth_failed = true;
  }
  enum class Mppe { Off, Stateless, Stateful };
  // What the server does.
  Auth auth = Auth::MsChapV2;
  std::string user = "alice", password = "correct horse";
  uint8_t client_ip[4] = {10, 99, 0, 2}, server_ip[4] = {10, 99, 0, 1}, dns1[4] = {10, 99, 0, 53}, dns2[4] = {10, 99, 0, 54};
  bool ipv6 = true;
  bool send_ra = true;
  Mppe mppe = Mppe::Off;
  int mppe_bits = 128;
  bool protocol_reject_ccp = false;   // answer CCP with Protocol-Reject
  bool answer_echo = true;
  bool bad_authenticator_response = false;
  int ms_error = 0;                   // MS-CHAPv2 failure code to answer with (691, 648) even for the right password
  bool allow_retry = false;           // R=1 in a 691 failure
  bool expired = false;               // MS-CHAPv2: the password has expired (E=648 R=1); a Change-Password is taken
  bool refuse_new_password = false;   // ... and answered with E=709
  bool change_offered = false;
  uint8_t ms_failure_id = 0;
  std::string changed_to;             // the new password the client sent
  bool compress = true;               // ask for and use PFC and ACFC
  bool mppc = false;                  // offer MPPC with MPPE (dropped if the client NAKs it away)
  bool mppc_send = false, mppc_receive = false;   // as agreed: the client asked for it / acked ours
  std::unique_ptr<media::mppc::Compressor> mppc_tx = std::make_unique<media::mppc::Compressor>();
  std::unique_ptr<media::mppc::Decompressor> mppc_rx = std::make_unique<media::mppc::Decompressor>();
  uint64_t mppc_bytes_in = 0, mppc_bytes_out = 0;   // what the client sent: before and after its compression
  uint32_t client_ccp = 0;            // the client's acked CCP request
  uint16_t mru = 1500;
  std::function<void(const std::vector<uint8_t>&)> send;          // a frame to the client (FF 03 included unless compressed)
  std::function<void(const uint8_t*, size_t)> deliver;            // an inner packet from the client
  DhcpInformServer* dhcp = nullptr;                               // answers the client's DHCPINFORM (as RRAS's relay does)

  // State.
  uint64_t now = 0;
  uint32_t magic = 0x13572468;
  uint8_t lcp_id = 1;
  bool lcp_our_acked = false, lcp_their_acked = false, lcp_open = false;
  bool client_pfc = false, client_acfc = false;   // the client may receive compressed
  uint64_t lcp_retry = 0;
  bool authed = false, auth_failed = false;
  uint8_t auth_id = 0;
  uint64_t auth_retry = 0;
  uint8_t challenge[16] = {};
  std::vector<uint8_t> md5_challenge;
  uint8_t nt[24] = {}, peer_challenge[16] = {};
  bool eap_identity_done = false;
  uint8_t eap_id = 0;
  uint8_t ms_master[16] = {};
  bool have_master = false;
  // NCPs: our request acked, theirs acked, our retransmission time.
  struct Ncp {
    bool ours = false, theirs = false, open = false, started = false, rejected = false;
    uint8_t id = 1;
    uint64_t retry = 0;
  } ipcp, ipv6cp, ccp;
  uint8_t client_iid[8] = {}, server_iid[8] = {0x02, 0, 0, 0, 0, 0, 0, 0x01};
  TestMppe tx, rx;
  uint32_t ccp_value = 0;
  bool terminated = false;          // the client ended the link
  int echo_requests = 0, reset_requests = 0, dropped = 0, ra_sent = 0, frames_in = 0;
  std::vector<std::string> events;

  uint32_t ccp_bits() const {
    const uint32_t key = mppe_bits == 128 ? 0x40 : mppe_bits == 56 ? 0x80 : 0x20;
    return key | (mppe == Mppe::Stateless ? 0x01000000u : 0) | (mppc ? 1u : 0u);
  }

  void frame_out(uint16_t protocol, const std::vector<uint8_t>& info) {
    std::vector<uint8_t> f;
    if (!(client_acfc && protocol != 0xC021)) f = {0xFF, 0x03};
    if (client_pfc && protocol < 0x100 && protocol != 0xC021) f.push_back(static_cast<uint8_t>(protocol));
    else f.push_back(static_cast<uint8_t>(protocol >> 8)), f.push_back(static_cast<uint8_t>(protocol));
    f.insert(f.end(), info.begin(), info.end());
    if (send) send(f);
  }
  void control(uint16_t protocol, uint8_t code, uint8_t id, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> p = {code, id, static_cast<uint8_t>((data.size() + 4) >> 8), static_cast<uint8_t>(data.size() + 4)};
    p.insert(p.end(), data.begin(), data.end());
    frame_out(protocol, p);
  }

  void lcp_request() {
    std::vector<uint8_t> o;
    if (mru != 1500) o.insert(o.end(), {1, 4, static_cast<uint8_t>(mru >> 8), static_cast<uint8_t>(mru)});
    switch (auth) {
      case Auth::Pap: o.insert(o.end(), {3, 4, 0xC0, 0x23}); break;
      case Auth::Chap: o.insert(o.end(), {3, 5, 0xC2, 0x23, 5}); break;
      case Auth::MsChapV2: o.insert(o.end(), {3, 5, 0xC2, 0x23, 0x81}); break;
      case Auth::EapMsChapV2: case Auth::EapMd5: case Auth::EapTls: case Auth::Peap: o.insert(o.end(), {3, 4, 0xC2, 0x27}); break;
      case Auth::None: break;
    }
    o.insert(o.end(), {5, 6, static_cast<uint8_t>(magic >> 24), static_cast<uint8_t>(magic >> 16), static_cast<uint8_t>(magic >> 8), static_cast<uint8_t>(magic)});
    if (compress) o.insert(o.end(), {7, 2, 8, 2});
    control(0xC021, 1, lcp_id, o);
    lcp_retry = now + 1000;
  }

  void start(uint64_t t) {
    now = t;
    lcp_request();
  }

  void poll(uint64_t t) {
    now = t;
    if (terminated) return;
    if (!lcp_our_acked && lcp_retry && now >= lcp_retry) lcp_request();
    if (lcp_open && !authed && !auth_failed && auth_retry && now >= auth_retry) auth_send_challenge(false);
    for (Ncp* n : {&ipcp, &ipv6cp, &ccp})
      if (n->started && !n->ours && !n->rejected && n->retry && now >= n->retry) ncp_request(*n);
  }

  // The server ends the link (LCP Terminate-Request).
  void terminate() { control(0xC021, 5, ++lcp_id, {'b', 'y', 'e'}); }

  bool send_ip(const uint8_t* p, size_t n) {
    if (!ipcp.open && !ipv6cp.open) return false;
    const uint16_t protocol = (p[0] >> 4) == 6 ? 0x57 : 0x21;
    if (mppe != Mppe::Off) {
      if (!ccp.open) return false;
      if (mppc_send) {
        std::vector<uint8_t> in = {static_cast<uint8_t>(protocol >> 8), static_cast<uint8_t>(protocol)};
        in.insert(in.end(), p, p + n);
        uint8_t header[2];
        const bool flushed = tx.begin(mppc_tx->flush_pending(), header);
        std::vector<uint8_t> packed(in.size());
        media::mppc::Compressor::Packet pk;
        if (!mppc_tx->compress(ConstByteView(in.data(), in.size()), ByteView(packed.data(), packed.size()), flushed, &pk)) return false;
        packed.resize(pk.length);
        tx.rc4.apply(ByteView(packed.data(), packed.size()));
        std::vector<uint8_t> f = {static_cast<uint8_t>(header[0] | (pk.flags & 0x60)), header[1]};
        f.insert(f.end(), packed.begin(), packed.end());
        frame_out(0xFD, f);
      } else {
        frame_out(0xFD, tx.encrypt(protocol, p, n));
      }
    } else {
      frame_out(protocol, std::vector<uint8_t>(p, p + n));
    }
    return true;
  }

  void input(const uint8_t* p, size_t n) {
    ++frames_in;
    size_t at = 0;
    if (n >= 2 && p[0] == 0xFF && p[1] == 0x03) at = 2;
    if (at >= n) return;
    uint16_t protocol;
    if (p[at] & 1) protocol = p[at++];
    else {
      if (at + 2 > n) return;
      protocol = static_cast<uint16_t>((p[at] << 8) | p[at + 1]);
      at += 2;
    }
    dispatch(protocol, std::vector<uint8_t>(p + at, p + n));
  }

  void dispatch(uint16_t protocol, const std::vector<uint8_t>& info) {
    if (protocol == 0xFD) {
      if (!ccp.open) return;
      uint16_t inner = 0;
      std::vector<uint8_t> plain;
      bool lost = false;
      if (!rx.decrypt(info.data(), info.size(), &inner, &plain, &lost, mppc_receive)) {
        ++dropped;
        if (lost) control(0x80FD, 14, ++ccp.id, {});
        return;
      }
      if (mppc_receive) {
        std::vector<uint8_t> out(4096);
        uint32_t length = 0;
        if (!mppc_rx->decompress(info[0], ConstByteView(plain.data(), plain.size()), ByteView(out.data(), out.size()), &length) || length < 2) {
          ++dropped;
          control(0x80FD, 14, ++ccp.id, {});
          return;
        }
        mppc_bytes_in += length;
        mppc_bytes_out += plain.size();
        inner = (out[0] & 1) ? out[0] : static_cast<uint16_t>((out[0] << 8) | out[1]);
        plain.assign(out.begin() + ((out[0] & 1) ? 1 : 2), out.begin() + length);
      }
      if (inner == 0x21 || inner == 0x57) deliver_ip(plain);
      return;
    }
    if (protocol == 0x21 || protocol == 0x57) {
      if (mppe != Mppe::Off) {
        ++dropped;
        return;
      }
      deliver_ip(info);
      return;
    }
    if (info.size() < 4) return;
    const uint8_t code = info[0], id = info[1];
    const size_t length = static_cast<size_t>((info[2] << 8) | info[3]);
    if (length < 4 || length > info.size()) return;
    const std::vector<uint8_t> data(info.begin() + 4, info.begin() + length);
    switch (protocol) {
      case 0xC021: lcp_input(code, id, data); break;
      case 0xC023: if (auth == Auth::Pap) pap_input(code, id, data); break;
      case 0xC223: if (auth == Auth::Chap || auth == Auth::MsChapV2) chap_input(code, id, data); break;
      case 0xC227: if (auth == Auth::EapMsChapV2 || auth == Auth::EapMd5 || tls_method()) eap_input(code, id, data); break;
      case 0x8021: ncp_input(ipcp, code, id, data); break;
      case 0x8057: if (ipv6) ncp_input(ipv6cp, code, id, data); else protocol_reject(protocol, info); break;
      case 0x80FD:
        if (protocol_reject_ccp || mppe == Mppe::Off) protocol_reject(protocol, info);
        else ncp_input(ccp, code, id, data);
        break;
      default: protocol_reject(protocol, info); break;
    }
  }

  void protocol_reject(uint16_t protocol, const std::vector<uint8_t>& info) {
    std::vector<uint8_t> d = {static_cast<uint8_t>(protocol >> 8), static_cast<uint8_t>(protocol)};
    d.insert(d.end(), info.begin(), info.end());
    control(0xC021, 8, ++lcp_id, d);
  }

  void lcp_input(uint8_t code, uint8_t id, const std::vector<uint8_t>& data) {
    switch (code) {
      case 1: {   // the client's request: everything it asks is fine, except our own magic number
        bool pfc = false, acfc = false;
        for (size_t i = 0; i + 2 <= data.size() && data[i + 1] >= 2;) {
          const uint8_t t = data[i], l = data[i + 1];
          if (t == 5 && l == 6 && data[i + 2] == static_cast<uint8_t>(magic >> 24) && data[i + 3] == static_cast<uint8_t>(magic >> 16) &&
              data[i + 4] == static_cast<uint8_t>(magic >> 8) && data[i + 5] == static_cast<uint8_t>(magic)) {
            control(0xC021, 3, id, {5, 6, 1, 2, 3, 4});
            return;
          }
          if (t == 7) pfc = true;
          if (t == 8) acfc = true;
          i += l;
        }
        control(0xC021, 2, id, data);
        client_pfc = pfc && compress;
        client_acfc = acfc && compress;
        lcp_their_acked = true;
        check_lcp();
        break;
      }
      case 2: if (id == lcp_id) lcp_our_acked = true, check_lcp(); break;
      case 3: case 4: ++lcp_id; lcp_request(); break;
      case 5: control(0xC021, 6, id, {}); terminated = true; events.push_back("terminated"); break;
      case 6: events.push_back("term-ack"); terminated = true; break;
      case 8: {
        const uint16_t p = data.size() >= 2 ? static_cast<uint16_t>((data[0] << 8) | data[1]) : 0;
        events.push_back("protocol-reject " + std::to_string(p));
        if (p == 0x8057) ipv6cp.rejected = true;
        break;
      }
      case 9: {
        ++echo_requests;
        if (!answer_echo || !lcp_open) break;
        std::vector<uint8_t> d = data;
        if (d.size() >= 4) d[0] = static_cast<uint8_t>(magic >> 24), d[1] = static_cast<uint8_t>(magic >> 16), d[2] = static_cast<uint8_t>(magic >> 8), d[3] = static_cast<uint8_t>(magic);
        control(0xC021, 10, id, d);
        break;
      }
      default: break;
    }
  }

  void check_lcp() {
    if (lcp_open || !lcp_our_acked || !lcp_their_acked) return;
    lcp_open = true;
    events.push_back("lcp-up");
    if (auth == Auth::None) auth_done();
    else if (auth != Auth::Pap) auth_send_challenge(true);
  }

  void auth_send_challenge(bool fresh) {
    if (fresh) ++auth_id;
    auth_retry = now + 3000;
    if (auth == Auth::Chap || auth == Auth::MsChapV2) {
      if (fresh) for (int i = 0; i < 16; ++i) challenge[i] = static_cast<uint8_t>(0x30 + i * 7 + auth_id);
      std::vector<uint8_t> d = {16};
      d.insert(d.end(), challenge, challenge + 16);
      d.insert(d.end(), {'s', 'r', 'v'});
      control(0xC223, 1, auth_id, d);
    } else if (tls_method()) {
      if (!eap_identity_done) control(0xC227, 1, auth_id, {1});
      else if (fresh) eap_method->start(*this);
      else control(0xC227, 1, auth_id, eap_last_request);
    } else if (auth == Auth::EapMsChapV2 || auth == Auth::EapMd5) {
      if (!eap_identity_done) {
        control(0xC227, 1, auth_id, {1});
      } else if (auth == Auth::EapMd5) {
        if (fresh) for (int i = 0; i < 16; ++i) challenge[i] = static_cast<uint8_t>(0x60 + i);
        std::vector<uint8_t> d = {4, 16};
        d.insert(d.end(), challenge, challenge + 16);
        control(0xC227, 1, auth_id, d);
      } else {
        if (fresh) for (int i = 0; i < 16; ++i) challenge[i] = static_cast<uint8_t>(0x90 + i * 3);
        std::vector<uint8_t> d = {26, 1, static_cast<uint8_t>(auth_id + 0x40), 0, 0, 16};
        d.insert(d.end(), challenge, challenge + 16);
        d.insert(d.end(), {'s', 'r', 'v'});
        const size_t ms_length = d.size() - 1;
        d[3] = static_cast<uint8_t>(ms_length >> 8);
        d[4] = static_cast<uint8_t>(ms_length);
        control(0xC227, 1, auth_id, d);
      }
    }
  }

  void pap_input(uint8_t code, uint8_t id, const std::vector<uint8_t>& data) {
    if (code != 1 || data.empty()) return;
    const size_t ul = data[0];
    if (1 + ul >= data.size()) return;
    const std::string u(data.begin() + 1, data.begin() + 1 + ul);
    const size_t pl = data[1 + ul];
    if (2 + ul + pl > data.size()) return;
    const std::string pw(data.begin() + 2 + ul, data.begin() + 2 + ul + pl);
    if (u == user && pw == password) {
      control(0xC023, 2, id, {7, 'w', 'e', 'l', 'c', 'o', 'm', 'e'});
      auth_done();
    } else {
      control(0xC023, 3, id, {4, 'n', 'o', 'p', 'e'});
      auth_failed = true;
    }
  }

  bool password_ok = false;   // the last Response carried the right (old) password
  bool check_ms(const std::vector<uint8_t>& value, const std::string& name) {
    memcpy(peer_challenge, value.data(), 16);
    memcpy(nt, value.data() + 24, 24);
    uint8_t expect[24];
    MsChapServerMath::nt_response(challenge, peer_challenge, user, password, expect);
    password_ok = name == user && memcmp(expect, nt, 24) == 0;
    return password_ok && ms_error == 0 && !expired;
  }

  // E=648 R=1 when the password has expired (and was right), else the configured error.
  bool offers_change() const { return expired && password_ok; }
  std::string ms_failure_text() {
    const int e = offers_change() ? 648 : ms_error ? ms_error : 691;
    std::string s = "E=" + std::to_string(e) + " R=" + (allow_retry || offers_change() ? "1" : "0") + " C=";
    static const char* x = "0123456789ABCDEF";
    // The next challenge.
    for (int i = 0; i < 16; ++i) challenge[i] = static_cast<uint8_t>(challenge[i] + 1);
    for (uint8_t b : challenge) s += x[b >> 4], s += x[b & 15];
    s += offers_change() ? " V=3 M=Password expired" : " V=3 M=Access denied";
    return s;
  }

  // A Change-Password's fields (RFC 2759 7, 8.9 - 8.13), checked as a server would: the new password out of the block (RC4 under the old
  // password's NT hash), the old hash encrypted with the new one, and the NT response with the new password to the challenge the failure
  // carried. True if all of it holds (the password is then the new one).
  bool take_change_password(const uint8_t* f) {
    uint8_t old_hash[16], new_hash[16];
    MsChapServerMath::nt_hash(password, old_hash);
    std::vector<uint8_t> block(f, f + 516);
    crypto::Rc4 rc4;
    (void)rc4.set_key(ConstByteView(old_hash, 16));
    rc4.apply(ByteView(block.data(), block.size()));
    const uint32_t n = block[512] | (block[513] << 8) | (block[514] << 16) | (uint32_t{block[515]} << 24);
    if (n > 512 || (n & 1) || n == 0) return false;
    std::string fresh;
    for (uint32_t i = 0; i < n; i += 2) {
      if (block[512 - n + i + 1] != 0) return false;   // (the tests' passwords are ASCII)
      fresh += static_cast<char>(block[512 - n + i]);
    }
    MsChapServerMath::nt_hash(fresh, new_hash);
    uint8_t encrypted[16];
    MsChapServerMath::des_encrypt(old_hash, new_hash, encrypted);
    MsChapServerMath::des_encrypt(old_hash + 8, new_hash + 7, encrypted + 8);
    if (memcmp(encrypted, f + 516, 16) != 0) return false;
    for (int i = 548; i < 556; ++i)
      if (f[i]) return false;
    if (f[580] || f[581]) return false;
    memcpy(peer_challenge, f + 532, 16);
    memcpy(nt, f + 556, 24);
    uint8_t expect[24];
    MsChapServerMath::nt_response(challenge, peer_challenge, user, fresh, expect);
    if (memcmp(expect, nt, 24) != 0) return false;
    if (refuse_new_password) return false;
    password = changed_to = fresh;
    expired = false;
    events.push_back("password-changed");
    return true;
  }

  std::vector<uint8_t> chap_result;   // the Success or Failure sent, sent again for a repeated Response (RFC 1994 4.2)
  uint8_t chap_result_code = 0;
  int repeated_responses = 0;

  void chap_success(uint8_t id) {
    std::string s = MsChapServerMath::authenticator_response(password, nt, peer_challenge, challenge, user);
    if (bad_authenticator_response) s[5] = s[5] == 'A' ? 'B' : 'A';
    s += " M=Welcome";
    chap_result_code = 3, chap_result.assign(s.begin(), s.end());
    control(0xC223, 3, id, std::vector<uint8_t>(s.begin(), s.end()));
    MsChapServerMath::master(password, nt, ms_master);
    have_master = true;
    auth_done();
  }

  void chap_input(uint8_t code, uint8_t id, const std::vector<uint8_t>& data) {
    if ((code != 2 && code != 7) || id != auth_id || data.empty()) return;
    if (authed || auth_failed) {
      ++repeated_responses;
      if (chap_result_code) control(0xC223, chap_result_code, id, chap_result);
      return;
    }
    if (code == 7) {   // Change-Password
      if (auth != Auth::MsChapV2 || !change_offered || data.size() != 582) return;
      change_offered = false;
      auth_retry = 0;
      if (take_change_password(data.data())) {
        chap_success(id);
      } else {
        const std::string s = "E=709 R=0 C=00000000000000000000000000000000 V=3 M=Password not changed";
        chap_result_code = 4, chap_result.assign(s.begin(), s.end());
        control(0xC223, 4, id, chap_result);
        auth_failed = true;
      }
      return;
    }
    const size_t vs = data[0];
    if (1 + vs > data.size()) return;
    const std::vector<uint8_t> value(data.begin() + 1, data.begin() + 1 + vs);
    const std::string name(data.begin() + 1 + vs, data.end());
    auth_retry = 0;
    if (auth == Auth::Chap) {
      uint8_t expect[16];
      crypto::Hasher md5(crypto::HashKind::Md5);
      md5.update(ConstByteView(&id, 1));
      md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(password.data()), password.size()));
      md5.update(ConstByteView(challenge, 16));
      md5.finish(expect);
      if (vs == 16 && memcmp(expect, value.data(), 16) == 0 && name == user) {
        chap_result_code = 3, chap_result = {'o', 'k'};
        control(0xC223, 3, id, {'o', 'k'});
        auth_done();
      } else {
        control(0xC223, 4, id, {'n', 'o'});
        auth_failed = true;
      }
      return;
    }
    if (vs != 49) return;
    if (check_ms(value, name)) {
      chap_success(id);
    } else {
      const bool change = offers_change();
      const std::string s = ms_failure_text();
      control(0xC223, 4, id, std::vector<uint8_t>(s.begin(), s.end()));
      if (change) {
        auth_id = static_cast<uint8_t>(id + 1);   // the Change-Password carries this identifier
        change_offered = true;
        events.push_back("change-offered");
      } else if (allow_retry && ms_error == 0) {
        auth_id = static_cast<uint8_t>(id + 1);   // the client answers the new challenge with this identifier
        events.push_back("retry-offered");
      } else {
        auth_failed = true;
      }
    }
  }

  void eap_input(uint8_t code, uint8_t id, const std::vector<uint8_t>& data) {
    if (code != 2 || id != auth_id || data.empty()) return;
    auth_retry = 0;
    const uint8_t type = data[0];
    if (type == 1) {
      if (std::string(data.begin() + 1, data.end()) != user) {
        control(0xC227, 4, ++auth_id, {});
        auth_failed = true;
        return;
      }
      eap_identity_done = true;
      auth_send_challenge(true);
      return;
    }
    if (tls_method()) {
      if (type == 3) events.push_back("eap-nak");
      eap_method->response(*this, id, data);
      return;
    }
    if (type == 3) {   // Nak
      events.push_back("eap-nak");
      control(0xC227, 4, ++auth_id, {});
      auth_failed = true;
      return;
    }
    if (type == 4 && auth == Auth::EapMd5) {
      uint8_t expect[16];
      crypto::Hasher md5(crypto::HashKind::Md5);
      md5.update(ConstByteView(&id, 1));
      md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(password.data()), password.size()));
      md5.update(ConstByteView(challenge, 16));
      md5.finish(expect);
      const bool ok = data.size() >= 18 && data[1] == 16 && memcmp(expect, data.data() + 2, 16) == 0;
      control(0xC227, ok ? 3 : 4, ++auth_id, {});
      if (ok) auth_done();
      else auth_failed = true;
      return;
    }
    if (type != 26 || data.size() < 2) return;
    const uint8_t op = data[1];
    auto success_request = [&] {
      std::string s = MsChapServerMath::authenticator_response(password, nt, peer_challenge, challenge, user);
      if (bad_authenticator_response) s[5] = s[5] == 'A' ? 'B' : 'A';
      s += " M=hello";
      std::vector<uint8_t> d = {26, 3, static_cast<uint8_t>(auth_id + 0x40), 0, 0};
      d.insert(d.end(), s.begin(), s.end());
      d[3] = static_cast<uint8_t>((d.size() - 1) >> 8);
      d[4] = static_cast<uint8_t>(d.size() - 1);
      control(0xC227, 1, ++auth_id, d);
      MsChapServerMath::master(password, nt, ms_master);
      have_master = true;
    };
    if (op == 2) {   // Response
      if (data.size() < 6 + 49) return;
      const std::vector<uint8_t> value(data.begin() + 6, data.begin() + 6 + 49);
      const std::string name(data.begin() + 6 + 49, data.end());
      if (check_ms(value, name)) {
        success_request();
      } else {
        change_offered = offers_change();
        if (change_offered) events.push_back("change-offered");
        const std::string s = ms_failure_text();
        ms_failure_id = static_cast<uint8_t>(auth_id + 0x40);
        std::vector<uint8_t> d = {26, 4, ms_failure_id, 0, 0};
        d.insert(d.end(), s.begin(), s.end());
        d[3] = static_cast<uint8_t>((d.size() - 1) >> 8);
        d[4] = static_cast<uint8_t>(d.size() - 1);
        control(0xC227, 1, ++auth_id, d);
      }
      return;
    }
    if (op == 7) {   // Change-Password (draft-kamath-pppext-eap-mschapv2 2): op, MS-CHAPv2-ID (the failure's + 1), MS-Length 586, the fields
      if (!change_offered || data.size() != 1 + 4 + 582 || data[2] != static_cast<uint8_t>(ms_failure_id + 1) || ((data[3] << 8) | data[4]) != 586) return;
      change_offered = false;
      if (take_change_password(data.data() + 5)) {
        success_request();
      } else {
        control(0xC227, 4, ++auth_id, {});
        auth_failed = true;
      }
      return;
    }
    if (op == 3) {   // the client accepted our proof
      control(0xC227, 3, ++auth_id, {});
      auth_done();
      return;
    }
    if (op == 4) {
      control(0xC227, 4, ++auth_id, {});
      auth_failed = true;
    }
  }

  void auth_done() {
    authed = true;
    auth_retry = 0;
    events.push_back("authenticated");
    ipcp.started = true;
    ncp_request(ipcp);
    if (ipv6) ipv6cp.started = true, ncp_request(ipv6cp);
    if (mppe != Mppe::Off && !protocol_reject_ccp) ccp.started = true, ncp_request(ccp);
  }

  void ncp_request(Ncp& n) {
    std::vector<uint8_t> o;
    uint16_t protocol = 0;
    if (&n == &ipcp) {
      protocol = 0x8021;
      o = {3, 6, server_ip[0], server_ip[1], server_ip[2], server_ip[3]};
    } else if (&n == &ipv6cp) {
      protocol = 0x8057;
      o = {1, 10};
      o.insert(o.end(), server_iid, server_iid + 8);
    } else {
      protocol = 0x80FD;
      const uint32_t v = ccp_bits();
      o = {18, 6, static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
    }
    control(protocol, 1, n.id, o);
    n.retry = now + 1000;
  }

  void ncp_input(Ncp& n, uint8_t code, uint8_t id, const std::vector<uint8_t>& data) {
    const uint16_t protocol = &n == &ipcp ? 0x8021 : &n == &ipv6cp ? 0x8057 : 0x80FD;
    if (!authed) return;
    if (!n.started) {
      n.started = true;
      ncp_request(n);
    }
    switch (code) {
      case 1: {
        std::vector<uint8_t> nak, rej;
        for (size_t i = 0; i + 2 <= data.size() && data[i + 1] >= 2 && i + data[i + 1] <= data.size();) {
          const uint8_t t = data[i], l = data[i + 1];
          const uint8_t* v = &data[i + 2];
          if (&n == &ipcp) {
            const uint8_t* want = t == 3 ? client_ip : t == 129 ? dns1 : t == 131 ? dns2 : nullptr;
            if (!want || l != 6) rej.insert(rej.end(), data.begin() + i, data.begin() + i + l);
            else if (memcmp(v, want, 4) != 0) nak.insert(nak.end(), {t, 6, want[0], want[1], want[2], want[3]});
          } else if (&n == &ipv6cp) {
            if (t != 1 || l != 10) rej.insert(rej.end(), data.begin() + i, data.begin() + i + l);
            else memcpy(client_iid, v, 8);
          } else {
            const uint32_t want = ccp_bits() & ~1u;   // (MPPC towards the client: if it asks)
            const uint32_t asked = (uint32_t{v[0]} << 24) | (uint32_t{v[1]} << 16) | (uint32_t{v[2]} << 8) | v[3];
            if (t != 18 || l != 6) rej.insert(rej.end(), data.begin() + i, data.begin() + i + l);
            else if ((asked & ~1u) != want)
              nak.insert(nak.end(), {18, 6, static_cast<uint8_t>(want >> 24), static_cast<uint8_t>(want >> 16), static_cast<uint8_t>(want >> 8), static_cast<uint8_t>(want | (asked & 1u))});   // (keeping MPPC if it asked)
            else client_ccp = asked;
          }
          i += l;
        }
        if (!rej.empty()) control(protocol, 4, id, rej);
        else if (!nak.empty()) control(protocol, 3, id, nak);
        else {
          control(protocol, 2, id, data);
          n.theirs = true;
          check_ncp(n);
        }
        break;
      }
      case 2: if (id == n.id) n.ours = true, check_ncp(n); break;
      case 3: case 4:
        // A CCP Nak that leaves out MPPC's bit: offered without it next time.
        if (&n == &ccp && code == 3 && data.size() >= 6 && data[0] == 18 && !(data[5] & 1)) mppc = false;
        ++n.id;
        ncp_request(n);
        break;
      case 5: control(protocol, 6, id, {}); n.open = false; break;
      case 14: if (&n == &ccp) ++reset_requests, tx.flush = true, control(protocol, 15, id, {}); break;
      default: break;
    }
  }

  void check_ncp(Ncp& n) {
    if (n.open || !n.ours || !n.theirs) return;
    n.open = true;
    if (&n == &ipcp) events.push_back("ipcp-up");
    if (&n == &ipv6cp) events.push_back("ipv6cp-up");
    if (&n == &ccp) {
      uint8_t send_key[16], receive_key[16];
      const size_t len = mppe_bits == 128 ? 16 : 8;
      if (eap_msk.size() >= 64) {
        // EAP-TLS and PEAP (RFC 3079 4, [MS-PEAP] 3.1.5.7): the server sends with the peer's receive key (MSK 32..63), receives with its
        // send key (MSK 0..31), truncated.
        memcpy(send_key, eap_msk.data() + 32, len);
        memcpy(receive_key, eap_msk.data(), len);
      } else {
        MsChapServerMath::start_key(ms_master, true, true, send_key, len);
        MsChapServerMath::start_key(ms_master, false, true, receive_key, len);
      }
      tx.start(send_key, mppe_bits, mppe == Mppe::Stateful);
      rx.start(receive_key, mppe_bits, mppe == Mppe::Stateful);
      mppc_send = (client_ccp & 1) != 0;
      mppc_receive = mppc;
      mppc_tx->restart();
      mppc_rx->restart();
      events.push_back("ccp-up");
    }
  }

  static uint16_t icmp6_sum(const uint8_t* src, const uint8_t* dst, const std::vector<uint8_t>& m) {
    uint32_t sum = 0;
    for (int i = 0; i < 16; i += 2) sum += (src[i] << 8) | src[i + 1], sum += (dst[i] << 8) | dst[i + 1];
    sum += static_cast<uint32_t>(m.size()) + 58;
    for (size_t i = 0; i < m.size(); i += 2) sum += (m[i] << 8) | (i + 1 < m.size() ? m[i + 1] : 0);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
  }

  void deliver_ip(const std::vector<uint8_t>& p) {
    // A router solicitation from the client: answer with the advertisement (prefix fd99::/64, RDNSS fd99::53, DNSSL corp.example).
    if (p.size() >= 48 && (p[0] >> 4) == 6 && p[6] == 58 && p[40] == 133) {
      if (send_ra) send_router_advertisement();
      return;
    }
    std::vector<uint8_t> answer;
    if (dhcp && dhcp->handle(p.data(), p.size(), &answer)) {
      if (!answer.empty()) send_ip(answer.data(), answer.size());
      return;
    }
    if (deliver) deliver(p.data(), p.size());
  }

  void send_router_advertisement() {
    uint8_t src[16] = {0xFE, 0x80}, dst[16] = {0xFF, 0x02};
    memcpy(src + 8, server_iid, 8);
    dst[15] = 1;
    std::vector<uint8_t> m = {134, 0, 0, 0, 64, 0, 0x07, 0x08, 0, 0, 0, 0, 0, 0, 0, 0};
    // Prefix information: fd99::/64, on-link and autonomous.
    std::vector<uint8_t> pio = {3, 4, 64, 0xC0, 0, 0, 0x1C, 0x20, 0, 0, 0x1C, 0x20, 0, 0, 0, 0, 0xFD, 0x99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    m.insert(m.end(), pio.begin(), pio.end());
    std::vector<uint8_t> rdnss = {25, 3, 0, 0, 0, 0, 0x0E, 0x10, 0xFD, 0x99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x53};
    m.insert(m.end(), rdnss.begin(), rdnss.end());
    std::vector<uint8_t> dnssl = {31, 3, 0, 0, 0, 0, 0x0E, 0x10, 4, 'c', 'o', 'r', 'p', 7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 0, 0, 0};
    m.insert(m.end(), dnssl.begin(), dnssl.end());
    const uint16_t sum = icmp6_sum(src, dst, m);
    m[2] = static_cast<uint8_t>(sum >> 8);
    m[3] = static_cast<uint8_t>(sum);
    std::vector<uint8_t> packet = {0x60, 0, 0, 0, static_cast<uint8_t>(m.size() >> 8), static_cast<uint8_t>(m.size()), 58, 255};
    packet.insert(packet.end(), src, src + 16);
    packet.insert(packet.end(), dst, dst + 16);
    packet.insert(packet.end(), m.begin(), m.end());
    ++ra_sent;
    send_ip(packet.data(), packet.size());
  }
};

}  // namespace vpntest
