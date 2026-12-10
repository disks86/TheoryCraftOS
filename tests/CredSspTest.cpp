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

int main() {
  test_nlmp_vectors();
  test_exchanges();
  test_damaged();
  test_sizes();
  test_subject_public_key();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("credssp tests passed\n");
  return 0;
}
