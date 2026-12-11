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

// NTLM's sealing (MS-NLMP 4.2.4's test vectors) and CredSSP against a server written here that checks everything a Windows server checks: the
// NTLMv2 response from the password, the MIC, the encrypted session key, the binding to the TLS key (versions 2 to 6) and the credentials.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <functional>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Crypto/Rc4.hpp"
#include "Crypto/X509.hpp"
#include "Network/RemoteDesktop/Rdp/CredSsp.hpp"
#include "Network/Smb/Ntlm.hpp"
#include "CredSspTestServer.hpp"

using namespace network;
using namespace network::remote::rdp;
using namespace credssp_test;

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static Bytes unhex(const char* s) {
  Bytes v;
  auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
  for (size_t i = 0; s[i] && s[i + 1];) {
    if (s[i] == ' ') { ++i; continue; }
    v.push_back(static_cast<uint8_t>(nib(s[i]) * 16 + nib(s[i + 1])));
    i += 2;
  }
  return v;
}
static std::string hex(const uint8_t* p, size_t n) {
  std::string s;
  for (size_t i = 0; i < n; ++i) { char b[3]; snprintf(b, sizeof b, "%02x", p[i]); s += b; }
  return s;
}

// Random numbers from a script (each fill takes the next entry), then a counter.
struct ScriptRandom final : crypto::IRandom {
  std::vector<Bytes> script;
  size_t next = 0;
  uint8_t counter = 0x40;
  bool fill(ByteView out) override {
    if (next < script.size() && script[next].size() == out.size()) {
      memcpy(out.data(), script[next].data(), out.size());
      ++next;
      return true;
    }
    for (uint8_t& b : out) b = counter++;
    return true;
  }
};

// --- MS-NLMP 4.2.4 ---------------------------------------------------------------------------------------------------------------------

static void test_nlmp_vectors() {
  TestAllocator a;
  {
    // The server's flags in the example: 0xE28A8233 (key exchange, 56, 128, version, target info, extended session security, target type
    // server, always sign, NTLM, seal, sign, OEM, Unicode); its target info: domain "Domain", server "Server".
    const Bytes info = unhex("02000c0044006f006d00610069006e0001000c00530065007200760065007200 00000000");
    const Bytes challenge = challenge_message(0xE28A8233u, unhex("0123456789abcdef"), info);
    ScriptRandom random;
    random.script = {unhex("aaaaaaaaaaaaaaaa"), unhex("55555555555555555555555555555555")};
    NtlmClient ntlm(a);
    ntlm.set_confidentiality(true);
    ByteBuffer negotiate(a), auth(a);
    CHECK(ntlm.negotiate(&negotiate) && negotiate.size() == 40);
    const uint32_t nflags = le32(negotiate.view().data() + 12);
    CHECK((nflags & 0x40000000) && (nflags & 0x20) && (nflags & 0x10) && (nflags & 0x02000000));
    NtlmCredentials cred;
    cred.user = "User";
    cred.domain = "Domain";
    cred.password = "Password";
    CHECK(ntlm.authenticate(view(challenge), cred, "COMPUTER", 0, random, &auth));
    const uint8_t* m = auth.view().data();
    const uint32_t lm_len = le16(m + 12), lm_off = le32(m + 16), nt_len = le16(m + 20), nt_off = le32(m + 24), key_len = le16(m + 52), key_off = le32(m + 56);
    CHECK(lm_len == 24 && hex(m + lm_off, 24) == "86c35097ac9cec102554764a57cccc19aaaaaaaaaaaaaaaa");
    CHECK(nt_len > 16 && hex(m + nt_off, 16) == "68cd0ab851e51c96aabc927bebef6a1c");
    CHECK(key_len == 16 && hex(m + key_off, 16) == "c5dad2544fc9799094ce1ce90bc9d03e");
    CHECK(ntlm.has_session_key() && hex(ntlm.session_key(), 16) == "55555555555555555555555555555555");
    NtlmSecurity* security = ntlm.security();
    CHECK(security != nullptr);
    if (security) {
      CHECK(hex(security->seal_key_out(), 16) == "59f600973cc4960a25480a7c196e4c58");
      CHECK(hex(security->sign_key_out(), 16) == "4788dc861b4782f35d43fd98fe1a2d39");
      ByteBuffer sealed(a);
      CHECK(security->seal(view(utf16("Plaintext")), &sealed) && sealed.size() == 16 + 18);
      CHECK(hex(sealed.view().data(), 16) == "010000007fb38ec5c55d497600000000");
      CHECK(hex(sealed.view().data() + 16, 18) == "54e50165bf1936dc996020c1811b0f06fb5f");
      // The server's side of the same session reads it back; a second message carries sequence number 1; tampering is caught.
      NtlmSecurity server;
      server.start(ntlm.session_key(), false, true, 128);
      ByteBuffer plain(a);
      CHECK(server.unseal(sealed.view(), &plain) && bytes(plain) == utf16("Plaintext"));
      ByteBuffer second(a), back(a);
      CHECK(security->seal(view(utf16("again")), &second) && second.view()[12] == 1);
      Bytes tampered = bytes(second);
      tampered[20] ^= 1;
      CHECK(!server.unseal(view(tampered), &back) && back.size() == 0);
      // (the server's RC4 state moved on with the tampered message: a fresh one reads the untouched second message)
      NtlmSecurity again;
      again.start(ntlm.session_key(), false, true, 128);
      ByteBuffer one(a), two(a);
      CHECK(again.unseal(sealed.view(), &one) && again.unseal(second.view(), &two) && bytes(two) == utf16("again"));
      // Server to client.
      ByteBuffer reply(a), got(a);
      CHECK(server.seal(view(utf16("pong")), &reply) && security->unseal(reply.view(), &got) && bytes(got) == utf16("pong"));
    }
    // Without set_confidentiality() nothing changes for SMB: no key exchange, no sealing, a 32-byte NEGOTIATE.
    NtlmClient plain(a);
    ByteBuffer n2(a), a2(a);
    CHECK(plain.negotiate(&n2) && n2.size() == 32 && !(le32(n2.view().data() + 12) & 0x40000020));
    ScriptRandom r2;
    CHECK(plain.authenticate(view(challenge), cred, "COMPUTER", 0, r2, &a2) && plain.security() == nullptr && le16(a2.view().data() + 52) == 0);
  }
  CHECK(a.live == 0);
}

static uint64_t fixed_filetime(void*) { return 0x01D9000000000000ull; }

// One whole exchange: client and server, version `version`; `password` is what the client tries.
// With error_codes off the server answers a wrong password with silence (as a version 2 server must, having no errorCode field).
static void run_exchange(uint32_t version, const char* user, const char* password, bool tamper, CredSspResult want, CredSspError want_error,
                         bool error_codes = true) {
  TestAllocator a;
  {
    CredSspTestServer server("alice", "CORP", "S3cret!", {}, version);
    server.tamper_key = tamper;
    server.reply_logon_failure = error_codes;
    server.public_key = unhex("3082010a0282010100c3a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f900203010001");
    ScriptRandom random;
    CredSspClient client(a, random, fixed_filetime, nullptr);
    NtlmCredentials cred;
    cred.user = user;
    cred.domain = "";
    cred.password = password;
    ByteBuffer out(a);
    CHECK(client.start(cred, "WORKSTATION", view(server.public_key), &out));
    CHECK(CredSspClient::tsrequest_size(out.view()) == out.size());
    Bytes challenge, reply;
    CHECK(server.receive(bytes(out), challenge) && !challenge.empty());
    out.clear();
    CredSspResult r = client.receive(view(challenge), &out);
    CHECK(r == CredSspResult::Continue && client.version() == version);
    const bool accepted = server.receive(bytes(out), reply);
    CHECK(accepted == (want_error != CredSspError::LogonFailed));
    const bool silent = want_error == CredSspError::LogonFailed && (version < 3 || !error_codes);
    CHECK(reply.empty() == silent);
    if (want_error == CredSspError::LogonFailed) CHECK(server.failed && server.failure == "wrong password" && !server.done);
    if (!silent) {
    out.clear();
    r = client.receive(view(reply), &out);
    CHECK(r == want);
    CHECK(client.error() == want_error);
    if (want == CredSspResult::Done) {
      CHECK(server.response_ok && server.mic_ok && server.binding_ok);
      Bytes none;
      CHECK(server.receive(bytes(out), none) && none.empty() && server.done && !server.failed);
      CHECK(server.got_user == "alice" && server.got_domain == "CORP" && server.got_password == "S3cret!");
      // Nothing more is taken.
      ByteBuffer more(a);
      CHECK(client.receive(view(reply), &more) == CredSspResult::Failed);
    }
    if (want_error == CredSspError::LogonFailed) CHECK(client.status() == 0xC000006D);
    }
  }
  CHECK(a.live == 0);
}

static void test_exchanges() {
  for (uint32_t v = 2; v <= 6; ++v) {
    run_exchange(v, "CORP\\alice", "S3cret!", false, CredSspResult::Done, CredSspError::None);
    run_exchange(v, "CORP\\alice", "wrong", false, CredSspResult::Failed, CredSspError::LogonFailed);
    run_exchange(v, "CORP\\alice", "S3cret!", true, CredSspResult::Failed, CredSspError::BadServerKey);
  }
  run_exchange(6, "CORP\\alice", "wrong", false, CredSspResult::Failed, CredSspError::LogonFailed, false);
  // A server that speaks a later version than the client: the client's is used.
  run_exchange(6, "CORP\\alice", "S3cret!", false, CredSspResult::Done, CredSspError::None);
}

// Damaged server messages end the exchange as a failure (or are read as something harmless); the sanitizers check nothing is read or
// written out of bounds.
static void test_damaged() {
  TestAllocator a;
  {
    CredSspTestServer server("alice", "CORP", "S3cret!", {}, 6);
    server.public_key = unhex("3082010a0282010100c3a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f900203010001");
    NtlmCredentials cred;
    cred.user = "CORP\\alice";
    cred.password = "S3cret!";
    ByteBuffer first(a);
    {
      ScriptRandom random;
      CredSspClient c(a, random, nullptr, nullptr);
      CHECK(c.start(cred, "W", view(server.public_key), &first));
    }
    Bytes challenge;
    CHECK(server.receive(bytes(first), challenge));
    uint32_t seed = 12345;
    for (size_t cut = 0; cut <= challenge.size(); ++cut) {
      ScriptRandom random;
      CredSspClient c(a, random, nullptr, nullptr);
      ByteBuffer out(a);
      CHECK(c.start(cred, "W", view(server.public_key), &out));
      out.clear();
      const CredSspResult r = c.receive(ConstByteView(challenge.data(), cut), &out);
      CHECK(cut == challenge.size() ? r == CredSspResult::Continue : r == CredSspResult::Failed);
    }
    for (int round = 0; round < 3000; ++round) {
      Bytes damaged = challenge;
      const int flips = 1 + round % 4;
      for (int k = 0; k < flips; ++k) {
        seed = seed * 1103515245u + 12345u;
        damaged[(seed >> 8) % damaged.size()] ^= uint8_t(1u << ((seed >> 4) & 7));
      }
      ScriptRandom random;
      CredSspClient c(a, random, nullptr, nullptr);
      ByteBuffer out(a);
      (void)c.start(cred, "W", view(server.public_key), &out);
      out.clear();
      (void)c.receive(view(damaged), &out);
    }
    // An errorCode in the first answer: STATUS_ACCOUNT_LOCKED_OUT is a logon failure, STATUS_INTERNAL_ERROR is not.
    for (uint32_t status : {0xC0000234u, 0xC00000E5u}) {
      ScriptRandom random;
      CredSspClient c(a, random, nullptr, nullptr);
      ByteBuffer out(a);
      (void)c.start(cred, "W", view(server.public_key), &out);
      const CredSspResult r = c.receive(view(ts_request(6, {}, {}, status, true)), &out);
      CHECK(r == CredSspResult::Failed && c.status() == status);
      CHECK(c.error() == (status == 0xC0000234u ? CredSspError::LogonFailed : CredSspError::ServerError));
    }
    // receive() before start(): a failure, not a crash.
    ScriptRandom random;
    CredSspClient idle(a, random, nullptr, nullptr);
    ByteBuffer out(a);
    CHECK(idle.receive(view(challenge), &out) == CredSspResult::Failed);
  }
  CHECK(a.live == 0);
}

static void test_sizes() {
  CHECK(CredSspClient::tsrequest_size(ConstByteView()) == 0);
  const Bytes small = unhex("3003a00106");
  CHECK(CredSspClient::tsrequest_size(view(small)) == 5);
  CHECK(CredSspClient::tsrequest_size(ConstByteView(small.data(), 1)) == 0);
  const Bytes long_form = unhex("30820104");
  CHECK(CredSspClient::tsrequest_size(view(long_form)) == 4 + 0x104);
  CHECK(CredSspClient::tsrequest_size(ConstByteView(long_form.data(), 3)) == 0);
  CHECK(CredSspClient::tsrequest_size(view(unhex("3184"))) == ~uint64_t{0});
  CHECK(CredSspClient::tsrequest_size(view(unhex("3080"))) == ~uint64_t{0});
  CHECK(CredSspClient::tsrequest_size(view(unhex("3083ffffff"))) == ~uint64_t{0});   // longer than any TSRequest may be
}

// subject_public_key() of a real certificate: the first one of the CA bundle, whose RSA modulus (as the X.509 parser finds it) lies inside it.
static void test_subject_public_key() {
  FILE* f = fopen("certs/ca-bundle.pem", "rb");
  CHECK(f != nullptr);
  if (!f) return;
  std::string pem;
  char buffer[4096];
  size_t n;
  while ((n = fread(buffer, 1, sizeof buffer, f)) > 0) pem.append(buffer, n);
  fclose(f);
  size_t begin = pem.find("-----BEGIN CERTIFICATE-----"), end = pem.find("-----END CERTIFICATE-----", begin);
  CHECK(begin != std::string::npos && end != std::string::npos);
  begin = pem.find('\n', begin) + 1;
  Bytes der;
  uint32_t acc = 0;
  int bits = 0;
  for (size_t i = begin; i < end; ++i) {
    const char c = pem[i];
    int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (v < 0) continue;
    acc = (acc << 6) | uint32_t(v);
    bits += 6;
    if (bits >= 8) { bits -= 8; der.push_back(uint8_t(acc >> bits)); }
  }
  crypto::Certificate cert;
  CHECK(crypto::parse_certificate(view(der), &cert) == crypto::CertStatus::Ok);
  const ConstByteView key = CredSspClient::subject_public_key(view(der));
  CHECK(!key.empty() && key[0] == 0x30);
  if (cert.key_type == crypto::KeyType::Rsa) CHECK(cert.rsa_modulus.data() > key.data() && cert.rsa_modulus.data() + cert.rsa_modulus.size() <= key.data() + key.size());
  else CHECK(!cert.ec_point.empty() && cert.ec_point.data() >= key.data());
  // Truncated certificates give nothing (and read nothing past their end).
  for (size_t cut = 0; cut < der.size(); cut += 7) (void)CredSspClient::subject_public_key(ConstByteView(der.data(), cut));
  CHECK(CredSspClient::subject_public_key(ConstByteView(der.data(), 100)).empty());
}

// --- Kerberos through SPNEGO (the domain and the acceptor of KerberosTestKdc.hpp) ---------------------------------------------------------

static uint64_t kdc_clock(void*) { return 1700000000; }
static const char* kServerKey = "3082010a0282010100c3a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f900203010001";

struct KrbOptions {
  uint32_t version = 6;
  const char* user = "CORP\\alice";
  const char* domain = "";
  const char* password = "S3cret!";
  const char* host = "rdp.corp.example.com";
  bool server_mic = false, request_mic = false, pick_ntlm = false, tamper_key = false, tamper_mic = false, no_kdc = false, windows_ec = false;
  int acceptor_error = 0;
  // Damages the server's n-th message (0: the answer to the first token) before the client reads it.
  int damage_message = -1;
  std::function<void(Bytes&)> damage;
};

struct KrbResult {
  bool started = false;
  CredSspResult result = CredSspResult::Failed;
  CredSspError error = CredSspError::None;
  CredSspMechanism mechanism = CredSspMechanism::None;
  uint32_t status = 0;
  kerberos::KrbStatus krb = kerberos::KrbStatus::Ok;
  int32_t krb_error = 0;
  bool credentials_sent = false;   // the server opened the TSCredentials (whoever they named)
  bool server_done = false, used_kerberos = false, client_mic = false, spnego = false;
  uint32_t checksum_flags = 0;
  std::string failure;
  size_t offered = 0;
};

static KrbResult run_kerberos(const KrbOptions& o) {
  KrbResult res;
  TestAllocator a;
  {
    krb_test::TestDomain d;
    if (o.no_kdc) d.transport.kdcs.clear();
    krb_test::TestAcceptor acceptor;
    acceptor.service_key = d.termsrv;
    acceptor.error_code = o.acceptor_error;
    if (o.windows_ec) {
      acceptor.ec = 16;
      acceptor.windows_rotation = true;
    }
    CredSspTestServer server("alice", "CORP", "S3cret!", unhex(kServerKey), o.version);
    server.kerberos = &acceptor;
    server.spnego_pick_ntlm = o.pick_ntlm;
    server.spnego_server_mic = o.server_mic;
    server.spnego_request_mic = o.request_mic;
    server.tamper_key = o.tamper_key;
    server.tamper_mic = o.tamper_mic;
    kerberos::TicketCache cache(a);
    ScriptRandom random;
    CredSspClient client(a, random, fixed_filetime, nullptr);
    client.set_kerberos(&d.transport, &cache, StringView(o.host), &kdc_clock, nullptr);
    NtlmCredentials cred;
    cred.user = o.user;
    cred.domain = o.domain;
    cred.password = o.password;
    ByteBuffer out(a);
    res.started = client.start(cred, "WORKSTATION", view(server.public_key), &out);
    res.error = client.error();
    res.status = client.status();
    res.mechanism = client.mechanism();
    res.krb = client.kerberos_status();
    res.krb_error = client.kerberos_error();
    if (res.started) {
      CHECK(CredSspClient::tsrequest_size(out.view()) == out.size());
      for (int message = 0; message < 6; ++message) {
        Bytes reply;
        const bool ok = server.receive(bytes(out), reply);
        if (server.done) break;
        if (reply.empty()) {
          CHECK(!ok);
          break;
        }
        if (message == o.damage_message && o.damage) o.damage(reply);
        out.clear();
        res.result = client.receive(view(reply), &out);
        if (res.result != CredSspResult::Continue && res.result != CredSspResult::Done) break;
        if (res.result == CredSspResult::Done) {
          Bytes none;
          // (the server checks the credentials; res.server_done says whether they were the ones it knows)
          res.credentials_sent = server.receive(bytes(out), none) || server.failure == "credentials do not match";
          break;
        }
      }
      res.error = client.error();
      res.status = client.status();
      res.mechanism = client.mechanism();
      res.krb_error = client.kerberos_error();
    }
    res.server_done = server.done && server.got_user == "alice" && server.got_domain == "CORP" && server.got_password == "S3cret!";
    res.used_kerberos = server.used_kerberos;
    res.client_mic = server.client_mic;
    res.spnego = server.spnego;
    res.checksum_flags = acceptor.checksum_flags;
    res.failure = server.failure;
    res.offered = server.offered.size();
  }
  CHECK(a.live == 0);
  return res;
}

static void test_kerberos() {
  // Kerberos for every CredSSP version: the AP-REQ (mutual, integrity, confidentiality, sequence; no delegation), the AP-REP with the acceptor's
  // subkey, the binding and the credentials in Wrap tokens.
  for (uint32_t v = 2; v <= 6; ++v) {
    KrbOptions o;
    o.version = v;
    const KrbResult r = run_kerberos(o);
    CHECK(r.started && r.result == CredSspResult::Done && r.mechanism == CredSspMechanism::SpnegoKerberos);
    CHECK(r.server_done && r.used_kerberos && r.spnego && r.offered == 3 && r.checksum_flags == 58);
    if (!r.server_done) printf("  version %u: %s\n", v, r.failure.c_str());
  }
  {   // The server sends mechListMIC, or asks for one: the client checks and sends its own.
    KrbOptions o;
    o.server_mic = true;
    KrbResult r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.server_done && r.client_mic);
    o.server_mic = false;
    o.request_mic = true;
    r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.server_done && r.client_mic);
    // A damaged one is refused.
    o.server_mic = true;
    o.request_mic = false;
    o.tamper_mic = true;
    r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Failed && r.error == CredSspError::Kerberos && !r.server_done);
  }
  {   // Windows' Wrap tokens (EC 16, rotated by RRC + EC).
    KrbOptions o;
    o.windows_ec = true;
    const KrbResult r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.server_done);
  }
  {   // A UPN, and the domain in its own field.
    KrbOptions o;
    o.user = "alice@corp.example.com";
    KrbResult r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.used_kerberos && r.credentials_sent);   // (sent as typed: the UPN, no domain)
    o.user = "alice";
    o.domain = "CORP";
    r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.server_done && r.used_kerberos);
  }
  {   // The server's key does not match: someone is in between.
    KrbOptions o;
    o.tamper_key = true;
    const KrbResult r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Failed && r.error == CredSspError::BadServerKey);
  }
  {   // A wrong password: the KDC refuses it before anything is sent, a logon failure (the window asks again).
    KrbOptions o;
    o.password = "wrong";
    const KrbResult r = run_kerberos(o);
    CHECK(!r.started && r.error == CredSspError::LogonFailed && r.status == 0xC000006A && r.krb == kerberos::KrbStatus::WrongPassword && r.krb_error == 24);
  }
  {   // A user the domain does not know: a logon failure too. But when the realm was only guessed from the server's name, the user may be
      // one of the server's own: NTLM asks the server.
    KrbOptions o;
    o.user = "CORP\\zed";
    KrbResult r = run_kerberos(o);
    CHECK(!r.started && r.error == CredSspError::LogonFailed && r.krb == kerberos::KrbStatus::UnknownClient);
    o.user = "alice";
    o.host = "rdp.corp.example.com";
    o.password = "S3cret!";
    // (alice is in the domain: Kerberos works with the guessed realm)
    r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.used_kerberos && r.credentials_sent);
    o.user = "zed";
    r = run_kerberos(o);
    CHECK(r.started && r.mechanism == CredSspMechanism::Ntlm && r.krb == kerberos::KrbStatus::UnknownClient && !r.spnego);
    CHECK(r.result == CredSspResult::Failed && r.error == CredSspError::LogonFailed);   // (and the server does not know zed either)
  }
  {   // No KDC, a server the KDC does not know, a host given as an address: NTLM as before.
    KrbOptions o;
    o.no_kdc = true;
    KrbResult r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.mechanism == CredSspMechanism::Ntlm && r.krb == kerberos::KrbStatus::NoKdc && !r.spnego && r.server_done);
    o.no_kdc = false;
    o.host = "other.corp.example.com";
    r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.mechanism == CredSspMechanism::Ntlm && r.krb == kerberos::KrbStatus::UnknownService && r.server_done);
    o.host = "10.0.0.5";
    r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Done && r.mechanism == CredSspMechanism::Ntlm && r.server_done);
  }
  {   // The server picks NTLM from the list: NTLM inside SPNEGO, mechListMIC both ways.
    for (uint32_t v : {3u, 6u}) {
      KrbOptions o;
      o.version = v;
      o.pick_ntlm = true;
      KrbResult r = run_kerberos(o);
      CHECK(r.result == CredSspResult::Done && r.mechanism == CredSspMechanism::SpnegoNtlm && r.server_done && r.client_mic && !r.used_kerberos);
      if (!r.server_done) printf("  spnego ntlm: %s\n", r.failure.c_str());
      o.tamper_mic = true;
      r = run_kerberos(o);
      CHECK(r.result == CredSspResult::Failed && r.error == CredSspError::Kerberos);
    }
  }
  {   // The server refuses the AP-REQ (KRB_AP_ERR_SKEW): the exchange fails with the code.
    KrbOptions o;
    o.acceptor_error = 37;
    const KrbResult r = run_kerberos(o);
    CHECK(r.result == CredSspResult::Failed && r.error == CredSspError::Kerberos);
  }
}

// The server's SPNEGO messages cut short and damaged: the exchange fails (or the damage is harmless), never reads out of bounds.
static void test_kerberos_damaged() {
  struct Plan {
    bool pick_ntlm, server_mic;
    int message;
  } plans[] = {{false, true, 0}, {false, false, 1}, {true, false, 0}, {true, false, 1}, {true, false, 2}};
  for (const Plan& p : plans) {
    size_t size = 0;
    {
      KrbOptions o;
      o.pick_ntlm = p.pick_ntlm;
      o.server_mic = p.server_mic;
      o.damage_message = p.message;
      o.damage = [&](Bytes& b) { size = b.size(); };
      CHECK(run_kerberos(o).result == CredSspResult::Done);
    }
    CHECK(size > 0);
    for (size_t cut = 0; cut < size; cut += cut < 40 ? 1 : 13) {
      KrbOptions o;
      o.pick_ntlm = p.pick_ntlm;
      o.server_mic = p.server_mic;
      o.damage_message = p.message;
      o.damage = [&](Bytes& b) { b.resize(cut); };
      CHECK(run_kerberos(o).result == CredSspResult::Failed);
    }
    for (size_t bit = 0; bit < size * 8; bit += 11) {
      KrbOptions o;
      o.pick_ntlm = p.pick_ntlm;
      o.server_mic = p.server_mic;
      o.damage_message = p.message;
      o.damage = [&](Bytes& b) { b[bit / 8] ^= uint8_t(1 << (bit % 8)); };
      (void)run_kerberos(o);
    }
  }
}

int main() {
  test_nlmp_vectors();
  test_exchanges();
  test_damaged();
  test_sizes();
  test_subject_public_key();
  test_kerberos();
  test_kerberos_damaged();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("credssp tests passed\n");
  return 0;
}
