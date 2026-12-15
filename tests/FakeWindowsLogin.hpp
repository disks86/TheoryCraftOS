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

// The server's end of a login with a Windows account, for the SQL Server tests: NTLMv2 by itself or inside SPNEGO, and Kerberos inside SPNEGO (with
// the acceptor of tests/KerberosTestKdc.hpp). It checks the proof of the password, the message integrity code, the service the login says it is for, and
// the channel binding. FakeSqlServer::windows takes it.
#pragma once
#include <string>
#include "CredSspTestServer.hpp"

struct FakeWindowsLogin {
  using Raw = credssp_test::Bytes;
  using T = credssp_test::CredSspTestServer;
  enum class Ends { Goes, Accepted, Refused };

  std::string user = "alice", domain = "CORP", password = "S3cret!", service = "MSSQLSvc/db.corp.example.com:1433";
  Raw tls_unique;                          // what the connection's binding is made from; empty: there must be none
  krb_test::TestAcceptor* kerberos = nullptr;
  bool pick_ntlm = false, request_mic = false, server_mic = false, damage_mic = false, no_time = false;

  std::string why;
  bool used_kerberos = false, used_spnego = false, client_mic = false;
  int tokens = 0;

  Ends take(const std::string& token, std::string* reply) {
    ++tokens;
    Raw answer;
    const Ends e = step(Raw(token.begin(), token.end()), &answer);
    reply->assign(answer.begin(), answer.end());
    return e;
  }

 private:
  enum class Wants { First, Negotiate, Authenticate, Mic, Nothing } wants = Wants::First;
  Raw mechanisms, negotiate_message, challenge;
  static constexpr uint8_t kChallenge[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  network::NtlmSecurity security;

  Ends refuse(const std::string& text) { return why = text, Ends::Refused; }
  Raw binding() const {
    if (tls_unique.empty()) return {};
    Raw b(16, 0);
    const std::string type = "tls-unique:";
    b.push_back(uint8_t(type.size() + tls_unique.size()));
    b.insert(b.end(), 3, 0);
    b.insert(b.end(), type.begin(), type.end());
    b.insert(b.end(), tls_unique.begin(), tls_unique.end());
    Raw h(16);
    crypto::hash(crypto::HashKind::Md5, credssp_test::view(b), h.data());
    return h;
  }
  Raw wrapped(int state, const Raw& mech, const Raw& token, const Raw& mic) { return used_spnego ? T::neg_token_resp(state, mech, token, mic) : token; }

  Ends step(const Raw& token, Raw* reply) {
    Raw inner = token, mic;
    if (wants == Wants::First && !token.empty() && token[0] == 0x60) return offered(token, reply);
    if (used_spnego) {
      krb_test::Node n;
      if (!krb_test::parse(token, &n) || n.tag != 0xA1 || n.sub.size() != 1) return refuse("not a NegTokenResp");
      const krb_test::Node *t = n.sub[0].get(2), *m = n.sub[0].get(3);
      inner = t ? t->value : Raw();
      mic = m ? m->value : Raw();
    }
    switch (wants) {
      case Wants::First: case Wants::Negotiate: return challenged(inner, reply);
      case Wants::Authenticate: return authenticated(inner, mic, reply);
      case Wants::Mic:
        if (mic.empty() || !kerberos->verify_mic(mechanisms, mic)) return refuse("the client's MIC");
        client_mic = true;
        wants = Wants::Nothing;
        return Ends::Accepted;
      default: return refuse("more than there should be");
    }
  }
  Ends offered(const Raw& token, Raw* reply) {
    used_spnego = true;
    krb_test::Node n;
    if (!krb_test::parse(token, &n) || n.sub.size() != 2 || n.sub[1].sub.size() != 1) return refuse("not a NegTokenInit");
    const krb_test::Node& init = n.sub[1].sub[0];
    if (!init.get(0) || init.get(0)->sub.size() != 3 || !init.get(2)) return refuse("the offer");
    mechanisms = init.get(0)->raw;
    if (pick_ntlm) {
      *reply = T::neg_token_resp(1, T::oid_ntlm(), {}, {});
      wants = Wants::Negotiate;
      return Ends::Goes;
    }
    Raw answer;
    if (kerberos) kerberos->expected_binding = binding();
    if (!kerberos || !kerberos->accept(init.get(2)->value, &answer)) return refuse("the ticket: " + (kerberos ? kerberos->why : std::string()));
    if (kerberos->error_code) {
      *reply = T::neg_token_resp(1, T::oid_ms_krb5(), answer, {});
      return Ends::Goes;
    }
    used_kerberos = true;
    Raw mic;
    if (server_mic) mic = kerberos->mic(mechanisms);
    if (damage_mic && !mic.empty()) mic.back() ^= 1;
    *reply = T::neg_token_resp(request_mic ? 3 : 0, T::oid_ms_krb5(), answer, mic);
    wants = request_mic || server_mic ? Wants::Mic : Wants::Nothing;
    return wants == Wants::Mic ? Ends::Goes : Ends::Accepted;
  }
  Ends challenged(const Raw& token, Raw* reply) {
    if (token.size() < 32 || memcmp(token.data(), "NTLMSSP\0\1\0\0\0", 12) != 0) return refuse("no NEGOTIATE_MESSAGE");
    negotiate_message = token;
    const Raw name = credssp_test::utf16(domain);
    const Raw time = no_time ? Raw() : Raw{7, 0, 8, 0, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x01};
    const Raw info = credssp_test::cat({Raw{2, 0, uint8_t(name.size()), 0}, name, time, Raw{0, 0, 0, 0}});
    challenge = credssp_test::challenge_message(0xE28A8235u, Raw(kChallenge, kChallenge + 8), info);
    *reply = wrapped(1, {}, challenge, {});
    wants = Wants::Authenticate;
    return Ends::Goes;
  }
  Ends authenticated(const Raw& m, const Raw& client_list_mic, Raw* reply) {
    using namespace credssp_test;
    wants = Wants::Nothing;
    if (m.size() < 88 || memcmp(m.data(), "NTLMSSP\0\3\0\0\0", 12) != 0) return refuse("no AUTHENTICATE_MESSAGE");
    auto field = [&](size_t at) {
      const uint32_t length = le16(&m[at]), offset = le32(&m[at + 4]);
      return uint64_t(offset) + length <= m.size() ? Raw(m.begin() + offset, m.begin() + offset + length) : Raw();
    };
    const Raw nt = field(20), dom = field(28), usr = field(36), key = field(52);
    if (narrow(usr.data(), usr.size()) != user || narrow(dom.data(), dom.size()) != domain || nt.size() < 48) return refuse("the user");
    credssp_test::MallocAllocator a;
    network::NtlmCredentials known;
    known.user = StringView(user.data(), user.size()), known.domain = StringView(domain.data(), domain.size()), known.password = StringView(password.data(), password.size());
    uint8_t ntowf[16], proof[16], base[16], exported[16];
    if (!network::NtlmClient::ntowf_v2(a, known, ntowf)) return refuse("memory");
    Raw input(kChallenge, kChallenge + 8);
    input.insert(input.end(), nt.begin() + 16, nt.end());
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(ntowf, 16), view(input), proof);
    if (memcmp(proof, nt.data(), 16) != 0) return refuse("the password");
    crypto::hmac(crypto::HashKind::Md5, ConstByteView(ntowf, 16), ConstByteView(proof, 16), base);
    memcpy(exported, base, 16);
    if (!key.empty()) {
      crypto::Rc4 rc4;
      if (key.size() != 16 || !rc4.set_key(ConstByteView(base, 16)) || !rc4.apply(view(key), ByteView(exported, 16))) return refuse("the key");
    }
    Raw target, bound;
    for (size_t at = 16 + 28; at + 4 <= nt.size();) {
      const uint32_t id = le16(&nt[at]), length = le16(&nt[at + 2]);
      if (id == 0 || at + 4 + length > nt.size()) break;
      const Raw value(nt.begin() + at + 4, nt.begin() + at + 4 + length);
      if (id == 9) target = value;
      if (id == 10) bound = value;
      at += 4 + length;
    }
    if (narrow(target.data(), target.size()) != service) return refuse("the service: " + narrow(target.data(), target.size()));
    if (bound != binding()) return refuse("the channel binding");
    if (!no_time) {
      Raw zeroed = m;
      for (int i = 0; i < 16; ++i) zeroed[72 + i] = 0;
      uint8_t mic[16];
      const Raw all = cat({negotiate_message, challenge, zeroed});
      crypto::hmac(crypto::HashKind::Md5, ConstByteView(exported, 16), view(all), mic);
      if (memcmp(mic, &m[72], 16) != 0) return refuse("the message integrity code");
    }
    if (used_spnego) {
      security.start(exported, false, true, 128);
      if (!security.verify(view(mechanisms), view(client_list_mic))) return refuse("the signature of the list");
      client_mic = true;
      ByteBuffer own(a);
      if (!security.sign(view(mechanisms), &own)) return refuse("memory");
      Raw mic = bytes(own);
      if (damage_mic) mic.back() ^= 1;
      *reply = T::neg_token_resp(0, {}, {}, mic);
    }
    return Ends::Accepted;
  }
};
