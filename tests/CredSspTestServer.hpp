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

// The server side of CredSSP (MS-CSSP) with NTLMv2 (MS-NLMP), for host tests. It checks what a Windows server checks: the NTLMv2 response
// against the password, the MIC (and the MsvAvFlags bit that says one is there), the encrypted session key, the client's binding to the TLS
// key (versions 2 to 6) and the TSCredentials it finally sends.
//
// With `kerberos` set (a TestAcceptor holding the service's key, from KerberosTestKdc.hpp) it also takes SPNEGO (RFC 4178) as Windows'
// Negotiate package does: a NegTokenInit with a Kerberos AP-REQ is answered with the AP-REP (mutual authentication), the binding and the
// credentials then come in RFC 4121 Wrap tokens, and mechListMIC is checked where RFC 4178 asks for it. With `spnego_pick_ntlm` it picks
// NTLM from the client's list instead (a server that cannot use the ticket) and runs NTLM inside SPNEGO, mechListMIC both ways.
//
//   CredSspTestServer server("alice", "CORP", "S3cret!", subject_public_key);
//   std::vector<uint8_t> reply;
//   server.receive(client_ts_request, reply);   // the next server TSRequest, or empty when there is nothing to send
//
// Link with src/Network/Smb/Ntlm.cpp, the Kerberos library and src/Crypto/*.cpp (it uses NtlmClient::ntowf_v2, NtlmSecurity, the RFC 3961
// encryption and the crypto primitives).
#pragma once

#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Crypto/Rc4.hpp"
#include "Network/Smb/Ntlm.hpp"
#include "KerberosTestKdc.hpp"

namespace credssp_test {

using Bytes = std::vector<uint8_t>;

struct MallocAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? malloc(size) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { free(p); }
};

inline uint32_t le16(const uint8_t* p) { return p[0] | (p[1] << 8); }
inline uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
inline ConstByteView view(const Bytes& v) { return ConstByteView(v.data(), v.size()); }
inline Bytes bytes(const ByteBuffer& b) { return Bytes(b.view().data(), b.view().data() + b.size()); }
inline Bytes utf16(const std::string& s) { Bytes v; for (char c : s) { v.push_back(uint8_t(c)); v.push_back(0); } return v; }
inline std::string narrow(const uint8_t* p, size_t n) { std::string s; for (size_t i = 0; i + 1 < n; i += 2) s += char(p[i]); return s; }

// --- DER ---

inline void der_len(Bytes& out, size_t n) {
  if (n < 0x80) { out.push_back(uint8_t(n)); return; }
  if (n <= 0xFF) { out.push_back(0x81); out.push_back(uint8_t(n)); return; }
  out.push_back(0x82); out.push_back(uint8_t(n >> 8)); out.push_back(uint8_t(n));
}
inline Bytes tlv(uint8_t tag, const Bytes& content) { Bytes o{tag}; der_len(o, content.size()); o.insert(o.end(), content.begin(), content.end()); return o; }
inline Bytes cat(std::initializer_list<Bytes> parts) { Bytes o; for (const Bytes& p : parts) o.insert(o.end(), p.begin(), p.end()); return o; }
// An INTEGER; negative_form writes all four bytes (an NTSTATUS such as 0xC000006D then reads as a negative number, as Windows sends it).
inline Bytes integer(uint32_t v, bool negative_form = false) {
  Bytes b = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
  if (!negative_form) {
    while (b.size() > 1 && b[0] == 0 && !(b[1] & 0x80)) b.erase(b.begin());
    if (b[0] & 0x80) b.insert(b.begin(), 0);
  }
  return tlv(0x02, b);
}
inline Bytes ts_request(uint32_t version, const Bytes& token, const Bytes& pub_key_auth, uint32_t error = 0, bool has_error = false) {
  Bytes body = tlv(0xA0, integer(version));
  if (!token.empty()) body = cat({body, tlv(0xA1, tlv(0x30, tlv(0x30, tlv(0xA0, tlv(0x04, token)))))});
  if (!pub_key_auth.empty()) body = cat({body, tlv(0xA3, tlv(0x04, pub_key_auth))});
  if (has_error) body = cat({body, tlv(0xA4, integer(error, true))});
  return tlv(0x30, body);
}

struct Der {
  const uint8_t* p;
  size_t n;
  bool next(uint8_t* tag, Der* content) {
    if (n < 2) return false;
    *tag = p[0];
    size_t len = p[1], h = 2;
    if (len & 0x80) {
      const size_t k = len & 0x7F;
      if (k == 0 || k > 3 || n < 2 + k) return false;
      len = 0;
      for (size_t i = 0; i < k; ++i) len = (len << 8) | p[2 + i];
      h = 2 + k;
    }
    if (len > n - h) return false;
    *content = Der{p + h, len};
    p += h + len;
    n -= h + len;
    return true;
  }
  Bytes bytes() const { return Bytes(p, p + n); }
};

struct ClientRequest {
  uint32_t version = 0;
  Bytes token, auth_info, pub_key_auth, nonce;
};
inline bool parse_request(const Bytes& data, ClientRequest* out) {
  Der whole{data.data(), data.size()}, seq, field;
  uint8_t tag;
  if (!whole.next(&tag, &seq) || tag != 0x30 || whole.n != 0) return false;
  while (seq.n) {
    uint8_t outer, itag;
    Der in;
    if (!seq.next(&outer, &field) || !field.next(&itag, &in)) return false;
    if (outer == 0xA0 && itag == 0x02) {
      out->version = 0;
      for (size_t i = 0; i < in.n; ++i) out->version = (out->version << 8) | in.p[i];
    } else if (outer == 0xA1) {
      Der item, tok, oct;
      uint8_t t1;
      if (!in.next(&t1, &item) || !item.next(&t1, &tok) || !tok.next(&t1, &oct)) return false;
      out->token = oct.bytes();
    } else if (outer == 0xA2) out->auth_info = in.bytes();
    else if (outer == 0xA3) out->pub_key_auth = in.bytes();
    else if (outer == 0xA5) out->nonce = in.bytes();
  }
  return true;
}

// An NTLM CHALLENGE_MESSAGE with no target name, the given flags and target info, and a version.
inline Bytes challenge_message(uint32_t flags, const Bytes& server_challenge, const Bytes& info) {
  Bytes m = {'N', 'T', 'L', 'M', 'S', 'S', 'P', 0, 2, 0, 0, 0};
  auto push16 = [&](uint32_t v) { m.push_back(uint8_t(v)); m.push_back(uint8_t(v >> 8)); };
  auto push32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) m.push_back(uint8_t(v >> (8 * i))); };
  push16(0); push16(0); push32(56);
  push32(flags);
  m.insert(m.end(), server_challenge.begin(), server_challenge.end());
  push32(0); push32(0);
  push16(uint32_t(info.size())); push16(uint32_t(info.size())); push32(56);
  const uint8_t version[8] = {6, 0, 0x70, 0x17, 0, 0, 0, 15};
  m.insert(m.end(), version, version + 8);
  m.insert(m.end(), info.begin(), info.end());
  return m;
}

inline void binding_hash(const char* magic, const Bytes& nonce, const Bytes& key, uint8_t out[32]) {
  crypto::Hasher sha(crypto::HashKind::Sha256);
  sha.update(ConstByteView(reinterpret_cast<const uint8_t*>(magic), strlen(magic) + 1));
  sha.update(view(nonce));
  sha.update(view(key));
  sha.finish(out);
}

struct CredSspTestServer {
  static constexpr uint32_t kStatusLogonFailure = 0xC000006D;

  CredSspTestServer(std::string user_name, std::string domain_name, std::string password_text, Bytes subject_public_key, uint32_t server_version = 6)
      : user(std::move(user_name)), domain(std::move(domain_name)), password(std::move(password_text)), public_key(std::move(subject_public_key)),
        version(server_version) {}

  // Settings.
  std::string user, domain, password;
  Bytes public_key;                    // the TLS certificate's SubjectPublicKey (CredSspClient::subject_public_key)
  uint32_t version;                    // the CredSSP version this server speaks (2..6)
  bool reply_logon_failure = true;     // a wrong user or password is answered with errorCode STATUS_LOGON_FAILURE (versions 3 and up only)
  bool tamper_key = false;             // corrupt the server's pubKeyAuth (a client must refuse it)
  uint32_t password_status = 0;        // the right password is answered with this errorCode (STATUS_PASSWORD_EXPIRED, ..._MUST_CHANGE)
  krb_test::TestAcceptor* kerberos = nullptr;   // SPNEGO with Kerberos (else SPNEGO is answered with NTLM)
  bool spnego_pick_ntlm = false;       // SPNEGO: choose NTLM even when the client offers Kerberos
  bool spnego_server_mic = false;      // SPNEGO with Kerberos: send mechListMIC with the AP-REP (then the client must send one)
  bool spnego_request_mic = false;     // SPNEGO with Kerberos: answer request-mic (the client must send one)
  bool tamper_mic = false;             // corrupt the server's mechListMIC
  uint8_t server_challenge[8] = {1, 2, 3, 4, 5, 6, 7, 8};

  // Results.
  bool done = false;                   // the client's TSCredentials were decrypted and matched user, domain and password
  bool failed = false;
  std::string failure;
  std::string got_user, got_domain, got_password;
  bool response_ok = false, mic_ok = false, binding_ok = false;
  bool spnego = false, used_kerberos = false, client_mic = false;   // SPNEGO was used; with Kerberos; the client's mechListMIC was checked
  std::vector<Bytes> offered;          // the mechanisms the client offered (their OIDs' DER), in its order

  // Consumes one TSRequest from the client and writes the server's next one into `reply` (empty when there is nothing to send: after the
  // credentials, or after a failure that gets no errorCode). Returns false when the exchange failed.
  bool receive(const Bytes& request, Bytes& reply) {
    reply.clear();
    if (done || failed) return fail("message after the exchange ended");
    ClientRequest r;
    if (!parse_request(request, &r)) return fail("malformed TSRequest");
    if (r.version < 2) return fail("bad client version");
    switch (step_) {
      case 0:
        if (r.token.size() > 10 && r.token[0] == 0x60) return spnego_init(r, reply);
        return negotiate(r, reply);
      case 1: return authenticate(r, reply);
      case 10: return spnego_negotiate(r, reply);
      case 11: return kerberos_binding(r, reply);
      default: return credentials(r);
    }
  }

 private:
  int step_ = 0;
  Bytes negotiate_, challenge_, nonce_;
  network::NtlmSecurity security_;
  MallocAllocator allocator_;

  bool fail(const char* why) {
    failed = true;
    failure = why;
    return false;
  }
  bool logon_failure(Bytes& reply, const char* why) {
    if (reply_logon_failure && version >= 3) reply = ts_request(version, {}, {}, kStatusLogonFailure, true);
    return fail(why);
  }

  Bytes mech_list_;                    // SPNEGO: the MechTypeList's DER
  Bytes client_mic_;

 public:
  static Bytes oid_ntlm() { return {0x06, 0x0A, 0x2B, 0x06, 0x01, 0x04, 0x01, 0x82, 0x37, 0x02, 0x02, 0x0A}; }
  static Bytes oid_krb5() { return {0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x12, 0x01, 0x02, 0x02}; }
  static Bytes oid_ms_krb5() { return {0x06, 0x09, 0x2A, 0x86, 0x48, 0x82, 0xF7, 0x12, 0x01, 0x02, 0x02}; }
  // NegTokenResp ::= [1] SEQUENCE { negState [0] ENUMERATED, supportedMech [1] OID, responseToken [2] OCTET STRING, mechListMIC [3] OCTET STRING }
  static Bytes neg_token_resp(int state, const Bytes& mech, const Bytes& token, const Bytes& mic) {
    Bytes b;
    if (state >= 0) b = tlv(0xA0, tlv(0x0A, {uint8_t(state)}));
    if (!mech.empty()) b = cat({b, tlv(0xA1, mech)});
    if (!token.empty()) b = cat({b, tlv(0xA2, tlv(0x04, token))});
    if (!mic.empty()) b = cat({b, tlv(0xA3, tlv(0x04, mic))});
    return tlv(0xA1, tlv(0x30, b));
  }

 private:
  // The client's NegTokenResp: its responseToken and mechListMIC.
  bool parse_resp(const Bytes& token, Bytes* response, Bytes* mic) {
    krb_test::Node n;
    if (!krb_test::parse(token, &n) || n.tag != 0xA1 || n.sub.size() != 1 || n.sub[0].tag != 0x30) return false;
    const krb_test::Node* t = n.sub[0].get(2);
    const krb_test::Node* m = n.sub[0].get(3);
    if (n.sub[0].get(0)) return false;   // (the client sends no state after its first token)
    *response = t ? t->value : Bytes();
    *mic = m ? m->value : Bytes();
    return true;
  }

  // NegTokenInit ::= 60 { SPNEGO OID, [0] SEQUENCE { mechTypes [0], reqFlags [1], mechToken [2], mechListMIC [3] } }
  bool spnego_init(const ClientRequest& r, Bytes& reply) {
    static const Bytes kSpnego = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x02};
    krb_test::Node n;
    if (!krb_test::parse(r.token, &n) || n.sub.size() != 2 || n.sub[0].tag != 0x06 || n.sub[0].value != kSpnego || n.sub[1].tag != 0xA0 ||
        n.sub[1].sub.size() != 1 || n.sub[1].sub[0].tag != 0x30)
      return fail("not a NegTokenInit");
    spnego = true;
    const krb_test::Node& init = n.sub[1].sub[0];
    const krb_test::Node* list = init.get(0);
    if (!list || list->tag != 0x30 || list->sub.empty()) return fail("no mechTypes");
    mech_list_ = list->raw;
    for (const krb_test::Node& m : list->sub) offered.push_back(m.raw);
    const krb_test::Node* token = init.get(2);
    bool ntlm_offered = false;
    for (const Bytes& m : offered) ntlm_offered |= m == oid_ntlm();
    const bool krb_first = offered[0] == oid_ms_krb5() || offered[0] == oid_krb5();
    if (!kerberos || spnego_pick_ntlm || !krb_first) {
      if (!ntlm_offered) return fail("no mechanism in common");
      // NTLM, which is not the first mechanism: accept-incomplete with NTLM as the supportedMech, no token (the optimistic one was not NTLM's).
      reply = ts_request(version, neg_token_resp(1, oid_ntlm(), {}, {}), {});
      step_ = 10;
      return true;
    }
    if (!token || token->tag != 0x04) return fail("no optimistic Kerberos token");
    Bytes ap_rep;
    if (!kerberos->accept(token->value, &ap_rep)) return fail(("AP-REQ refused: " + kerberos->why).c_str());
    if (kerberos->error_code) {
      reply = ts_request(version, neg_token_resp(2, {}, ap_rep, {}), {});
      return fail("KRB-ERROR sent");
    }
    used_kerberos = true;
    Bytes mic;
    if (spnego_server_mic) {
      mic = kerberos->mic(mech_list_);
      if (tamper_mic && !mic.empty()) mic.back() ^= 1;
    }
    // Windows answers with the OID the client listed first.
    reply = ts_request(version, neg_token_resp(spnego_request_mic ? 3 : 0, offered[0], ap_rep, mic), {});
    step_ = 11;
    return true;
  }

  // NTLM inside SPNEGO: the NEGOTIATE_MESSAGE in a NegTokenResp, answered with the CHALLENGE_MESSAGE in one.
  bool spnego_negotiate(const ClientRequest& r, Bytes& reply) {
    Bytes inner, mic;
    if (!parse_resp(r.token, &inner, &mic) || !mic.empty()) return fail("malformed NegTokenResp");
    ClientRequest n = r;
    n.token = inner;
    if (!negotiate(n, reply)) return false;
    reply = ts_request(version, neg_token_resp(1, {}, challenge_, {}), {});
    return true;
  }

  Bytes expected_binding() const {
    if (version >= 5) {
      uint8_t h[32];
      binding_hash("CredSSP Client-To-Server Binding Hash", nonce_, public_key, h);
      return Bytes(h, h + 32);
    }
    return public_key;
  }
  Bytes server_binding() const {
    Bytes answer;
    if (version >= 5) {
      uint8_t h[32];
      binding_hash("CredSSP Server-To-Client Binding Hash", nonce_, public_key, h);
      answer.assign(h, h + 32);
    } else {
      answer = public_key;
      if (!answer.empty()) answer[0] = uint8_t(answer[0] + 1);
    }
    if (tamper_key && answer.size() > 1) answer[1] ^= 0x80;
    return answer;
  }

  // Kerberos: the client's mechListMIC (where one is due), then its binding in a Wrap token.
  bool kerberos_binding(const ClientRequest& r, Bytes& reply) {
    Bytes inner, mic;
    if (!r.token.empty() && (!parse_resp(r.token, &inner, &mic) || !inner.empty())) return fail("malformed NegTokenResp");
    if ((spnego_server_mic || spnego_request_mic) && mic.empty()) return fail("no mechListMIC from the client");
    if (!mic.empty()) {
      if (!kerberos->verify_mic(mech_list_, mic)) return fail(("client's mechListMIC: " + kerberos->why).c_str());
      client_mic = true;
    }
    if (version >= 5) {
      if (r.nonce.size() != 32) return fail("no clientNonce");
      nonce_ = r.nonce;
    }
    Bytes plain;
    if (r.pub_key_auth.empty() || !kerberos->unwrap(r.pub_key_auth, &plain)) return fail(("pubKeyAuth does not unwrap: " + kerberos->why).c_str());
    binding_ok = plain == expected_binding();
    if (!binding_ok) return fail("client's pubKeyAuth does not match the TLS key");
    reply = ts_request(version, {}, kerberos->wrap(server_binding()));
    step_ = 2;
    return true;
  }

  bool negotiate(const ClientRequest& r, Bytes& reply) {
    if (r.token.size() < 32 || memcmp(r.token.data(), "NTLMSSP\0\1\0\0\0", 12) != 0) return fail("no NTLM NEGOTIATE_MESSAGE");
    const uint32_t flags = le32(&r.token[12]);
    if (!(flags & 0x20) || !(flags & 0x40000000)) return fail("client did not ask for sealing and key exchange");
    negotiate_ = r.token;
    const Bytes info = cat({Bytes{2, 0, uint8_t(utf16(domain).size()), 0}, utf16(domain), Bytes{1, 0, 12, 0}, utf16("SERVER"),
                            Bytes{7, 0, 8, 0, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x01}, Bytes{0, 0, 0, 0}});
    challenge_ = challenge_message(0xE28A8235u, Bytes(server_challenge, server_challenge + 8), info);
    reply = ts_request(version, challenge_, {});
    step_ = 1;
    return true;
  }

  bool authenticate(const ClientRequest& request, Bytes& reply) {
    ClientRequest r = request;
    if (spnego) {
      Bytes inner;
      if (!parse_resp(request.token, &inner, &client_mic_)) return fail("malformed NegTokenResp");
      r.token = inner;
      if (client_mic_.empty()) return fail("no mechListMIC from the client");
    }
    const Bytes& m = r.token;
    if (m.size() < 88 || memcmp(m.data(), "NTLMSSP\0\3\0\0\0", 12) != 0) return fail("no NTLM AUTHENTICATE_MESSAGE");
    auto field = [&](size_t at) {
      const uint32_t len = le16(&m[at]), off = le32(&m[at + 4]);
      return uint64_t(off) + len <= m.size() ? Bytes(m.begin() + off, m.begin() + off + len) : Bytes();
    };
    const Bytes nt = field(20), dom = field(28), usr = field(36), key = field(52);
    const uint32_t flags = le32(&m[60]);
    got_user = narrow(usr.data(), usr.size());
    got_domain = narrow(dom.data(), dom.size());
    if (nt.size() < 16 + 28) return logon_failure(reply, "no NTLMv2 response");
    if (got_user != user || got_domain != domain) return logon_failure(reply, "unknown user or domain");
    network::NtlmCredentials known;
    known.user = StringView(user.data(), user.size());
    known.domain = StringView(domain.data(), domain.size());
    known.password = StringView(password.data(), password.size());
    uint8_t ntowf[16], proof[16], base[16];
    if (!network::NtlmClient::ntowf_v2(allocator_, known, ntowf)) return fail("NTOWFv2");
    Bytes input(server_challenge, server_challenge + 8);
    input.insert(input.end(), nt.begin() + 16, nt.end());
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(ntowf, 16), view(input), proof);
    response_ok = memcmp(proof, nt.data(), 16) == 0;
    if (!response_ok) return logon_failure(reply, "wrong password");
    if (password_status) {   // (right, but it may not be used until it is changed)
      reply = ts_request(version, {}, {}, password_status, true);
      return fail("password must be changed");
    }
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(ntowf, 16), ConstByteView(proof, 16), base);
    uint8_t exported[16];
    crypto::Rc4 rc4;
    if (!(flags & 0x40000000) || !(flags & 0x20) || key.size() != 16 || !rc4.set_key(ConstByteView(base, 16)) || !rc4.apply(view(key), ByteView(exported, 16)))
      return fail("no key exchange or sealing");
    // The MIC over all three messages (its own field zeroed) under the exported session key, flagged in MsvAvFlags.
    Bytes zeroed = m;
    for (int i = 0; i < 16; ++i) zeroed[72 + i] = 0;
    uint8_t mic[16];
    const Bytes all = cat({negotiate_, challenge_, zeroed});
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(exported, 16), view(all), mic);
    bool flagged = false;
    for (size_t at = 16 + 28; at + 4 <= nt.size();) {
      const uint32_t id = le16(&nt[at]), len = le16(&nt[at + 2]);
      if (id == 0) break;
      if (id == 6 && len == 4 && at + 8 <= nt.size() && (le32(&nt[at + 4]) & 2)) flagged = true;
      at += 4 + len;
    }
    mic_ok = flagged && memcmp(mic, &m[72], 16) == 0;
    if (!mic_ok) return fail("bad MIC");
    security_.start(exported, false, true, 128);
    if (spnego) {
      // RFC 4178 5: NTLM was not the first mechanism offered, so both ends send mechListMIC (GSS_GetMIC over the MechTypeList).
      if (!security_.verify(view(mech_list_), view(client_mic_))) return fail("bad mechListMIC");
      client_mic = true;
    }
    // The client's binding to the TLS key.
    ByteBuffer plain(allocator_);
    if (!security_.unseal(view(r.pub_key_auth), &plain)) return fail("pubKeyAuth does not unseal");
    Bytes expected;
    if (version >= 5) {
      if (r.nonce.size() != 32) return fail("no clientNonce");
      nonce_ = r.nonce;
      uint8_t h[32];
      binding_hash("CredSSP Client-To-Server Binding Hash", nonce_, public_key, h);
      expected.assign(h, h + 32);
    } else {
      expected = public_key;
    }
    binding_ok = bytes(plain) == expected;
    if (!binding_ok) return fail("client's pubKeyAuth does not match the TLS key");
    Bytes answer;
    if (version >= 5) {
      uint8_t h[32];
      binding_hash("CredSSP Server-To-Client Binding Hash", nonce_, public_key, h);
      answer.assign(h, h + 32);
    } else {
      answer = public_key;
      if (!answer.empty()) answer[0] = uint8_t(answer[0] + 1);
    }
    if (tamper_key && answer.size() > 1) answer[1] ^= 0x80;
    Bytes final_token;
    if (spnego) {
      ByteBuffer mic(allocator_);
      if (!security_.sign(view(mech_list_), &mic)) return fail("sign");
      Bytes m2 = bytes(mic);
      if (tamper_mic) m2.back() ^= 1;
      final_token = neg_token_resp(0, {}, {}, m2);
    }
    ByteBuffer sealed(allocator_);
    if (!security_.seal(view(answer), &sealed)) return fail("seal");
    reply = ts_request(version, final_token, bytes(sealed));
    step_ = 2;
    return true;
  }

  bool credentials(const ClientRequest& r) {
    ByteBuffer plain(allocator_);
    Bytes creds;
    if (used_kerberos) {
      if (r.auth_info.empty() || !kerberos->unwrap(r.auth_info, &creds)) return fail("authInfo does not unwrap");
    } else {
      if (r.auth_info.empty() || !security_.unseal(view(r.auth_info), &plain)) return fail("authInfo does not unseal");
      creds = bytes(plain);
    }
    Der whole{creds.data(), creds.size()}, seq, f, in, pw, field, inner;
    uint8_t tag;
    if (!whole.next(&tag, &seq) || tag != 0x30) return fail("malformed TSCredentials");
    uint32_t type = 0;
    Bytes password_creds;
    while (seq.n) {
      uint8_t outer;
      if (!seq.next(&outer, &f) || !f.next(&tag, &in)) return fail("malformed TSCredentials");
      if (outer == 0xA0) type = in.n ? in.p[in.n - 1] : 0;
      if (outer == 0xA1) password_creds = in.bytes();
    }
    Der p{password_creds.data(), password_creds.size()};
    if (type != 1 || !p.next(&tag, &pw) || tag != 0x30) return fail("not TSPasswordCreds");
    while (pw.n) {
      uint8_t outer;
      if (!pw.next(&outer, &field) || !field.next(&tag, &inner)) return fail("malformed TSPasswordCreds");
      if (outer == 0xA0) got_domain = narrow(inner.p, inner.n);
      if (outer == 0xA1) got_user = narrow(inner.p, inner.n);
      if (outer == 0xA2) got_password = narrow(inner.p, inner.n);
    }
    if (got_domain != domain || got_user != user || got_password != password) return fail("credentials do not match");
    done = true;
    step_ = 3;
    return true;
  }
};

}  // namespace credssp_test
