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

#include "Network/RemoteDesktop/Rdp/RdpLicensing.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Rc4.hpp"
#include "Crypto/Rsa.hpp"
#include "Crypto/X509.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

namespace {

// Message types and preamble flags (MS-RDPBCGR 2.2.1.12.1.1).
constexpr uint8_t kLicenseRequest = 0x01, kPlatformChallenge = 0x02, kNewLicense = 0x03, kUpgradeLicense = 0x04, kNewLicenseRequest = 0x13,
                  kPlatformChallengeResponse = 0x15, kErrorAlert = 0xFF;
constexpr uint8_t kPreambleVersion3 = 0x03, kExtendedErrors = 0x80;

// Binary blob types (2.2.1.12.1.2).
constexpr uint16_t kBlobRandom = 0x0002, kBlobEncryptedData = 0x0009, kBlobUserName = 0x000F, kBlobMachineName = 0x0010;
constexpr uint16_t kBlobRsaKey = 0x0006;

// Error alert codes and state transitions (2.2.1.12.1.3).
constexpr uint32_t kStatusValidClient = 0x07;
constexpr uint32_t kTransitionTotalAbort = 1, kTransitionNone = 2, kTransitionResetToStart = 3, kTransitionResend = 4;

constexpr uint32_t kKeyExchangeRsa = 1;
constexpr uint32_t kPlatformId = 0x04000000 /* CLIENT_OS_ID_WINNT_POST_52 */ | 0x00010000 /* CLIENT_IMAGE_ID_MICROSOFT */;
constexpr uint32_t kMaxModulusBytes = 512;

// SaltedHash(S, I, R1, R2) = MD5(S + SHA1(I + S + R1 + R2)) (MS-RDPBCGR 5.3.5.1), 16 bytes.
void salted_hash(ConstByteView secret, ConstByteView salt, const uint8_t* r1, const uint8_t* r2, uint8_t out[16]) {
  uint8_t sha[20];
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(salt);
  sha1.update(secret);
  sha1.update(ConstByteView(r1, 32));
  sha1.update(ConstByteView(r2, 32));
  sha1.finish(sha);
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(secret);
  md5.update(ConstByteView(sha, sizeof sha));
  md5.finish(out);
}

// The 48 bytes of three salted hashes with the salts "A", "BB", "CCC".
void triple_hash(ConstByteView secret, const uint8_t* r1, const uint8_t* r2, uint8_t out[48]) {
  static const uint8_t kSalts[] = {'A', 'B', 'B', 'C', 'C', 'C'};
  salted_hash(secret, ConstByteView(kSalts, 1), r1, r2, out);
  salted_hash(secret, ConstByteView(kSalts + 1, 2), r1, r2, out + 16);
  salted_hash(secret, ConstByteView(kSalts + 3, 3), r1, r2, out + 32);
}

bool put_blob(ByteBuffer* out, uint16_t type, ConstByteView data) {
  return data.size() <= 0xFFFF && out->put16(type) && out->put16(static_cast<uint32_t>(data.size())) && out->append(data);
}

// A LICENSE_BINARY_BLOB; `type` is not checked (servers fill in different ones for the same field).
bool read_blob(ByteReader& r, ConstByteView* data) {
  r.le16();
  const uint16_t length = r.le16();
  *data = r.take(length);
  return r.ok();
}

// A string as an ANSI blob with its terminating zero; what is not ASCII becomes '?'.
bool put_ansi_blob(ByteBuffer* out, uint16_t type, StringView text) {
  if (text.size() > 0xFFFE) [[unlikely]] return false;
  bool ok = out->put16(type) && out->put16(static_cast<uint32_t>(text.size() + 1));
  for (char ch : text) ok = ok && out->put8(static_cast<uint8_t>(ch) < 0x80 ? static_cast<uint8_t>(ch) : '?');
  return ok && out->put8(0);
}

void wipe(uint8_t* p, uint64_t n) {
  volatile uint8_t* v = p;
  for (uint64_t i = 0; i < n; ++i) v[i] = 0;
}

}  // namespace

struct RdpLicensing::State {
  uint8_t client_random[32] = {}, server_random[32] = {}, premaster[48] = {};
  uint8_t mac_salt[16] = {}, licensing_key[16] = {};
  bool have_keys = false;
  explicit State(allocators::IAllocator& allocator) : last(allocator) {}
  ~State() {
    wipe(premaster, sizeof premaster);
    wipe(mac_salt, sizeof mac_salt);
    wipe(licensing_key, sizeof licensing_key);
  }
  ByteBuffer last;   // the last message sent (the server may ask for it again)
};

RdpLicensing::RdpLicensing(allocators::IAllocator& allocator, crypto::IRandom& random)
    : allocator_(allocator), random_(random), user_(allocator), machine_(allocator), error_(allocator) {}

RdpLicensing::~RdpLicensing() = default;

bool RdpLicensing::set_client(StringView user, StringView machine) { return user_.assign(user) && machine_.assign(machine); }

void RdpLicensing::derive_keys(const uint8_t premaster[48], const uint8_t client_random[32], const uint8_t server_random[32], uint8_t mac_salt[16],
                               uint8_t licensing_key[16]) {
  // MS-RDPELE 5.1.3: the master secret from the premaster secret, the session key blob from the master secret.
  uint8_t master[48], blob[48];
  triple_hash(ConstByteView(premaster, 48), client_random, server_random, master);
  triple_hash(ConstByteView(master, 48), server_random, client_random, blob);
  for (int i = 0; i < 16; ++i) mac_salt[i] = blob[i];
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(ConstByteView(blob + 16, 16));
  md5.update(ConstByteView(client_random, 32));
  md5.update(ConstByteView(server_random, 32));
  md5.finish(licensing_key);
  wipe(master, sizeof master);
  wipe(blob, sizeof blob);
}

void RdpLicensing::mac(const uint8_t mac_salt[16], ConstByteView data, uint8_t out[16]) {
  // MS-RDPBCGR 5.3.6.1, with the 16-byte MAC salt as the key.
  uint8_t pad[48], sha[20];
  const uint32_t n = static_cast<uint32_t>(data.size());
  const uint8_t length[4] = {static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n >> 16), static_cast<uint8_t>(n >> 24)};
  crypto::Hasher sha1(crypto::HashKind::Sha1);
  sha1.update(ConstByteView(mac_salt, 16));
  for (uint8_t& b : pad) b = 0x36;
  sha1.update(ConstByteView(pad, 40));
  sha1.update(ConstByteView(length, 4));
  sha1.update(data);
  sha1.finish(sha);
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(ConstByteView(mac_salt, 16));
  for (uint8_t& b : pad) b = 0x5C;
  md5.update(ConstByteView(pad, 48));
  md5.update(ConstByteView(sha, 20));
  md5.finish(out);
}

RdpLicensing::Result RdpLicensing::fail(StringView why) {
  (void)error_.assign(why);
  return Result::Failed;
}

RdpLicensing::Result RdpLicensing::receive(ConstByteView pdu, ByteBuffer* out) {
  ByteReader r(pdu);
  const uint8_t type = r.u8();
  r.u8();   // flags
  const uint16_t size = r.le16();
  if (!r.ok() || size < 4 || size > pdu.size()) [[unlikely]] return fail("the licensing message is not valid");
  const ConstByteView body = pdu.subview(4, size - 4u);
  switch (type) {
    case kLicenseRequest: return on_license_request(body, out);
    case kPlatformChallenge: return on_platform_challenge(body, out);
    case kNewLicense:
    case kUpgradeLicense: return on_new_license(body);
    case kErrorAlert: return on_error_alert(body, out);
    default: return fail("the server sent a licensing message this program does not know");
  }
}

RdpLicensing::Result RdpLicensing::on_license_request(ConstByteView body, ByteBuffer* out) {
  ByteReader r(body);
  if (!state_) {
    state_ = UniquePointer<State>::make(allocator_, allocator_);
    if (!state_) [[unlikely]] return fail("out of memory");
  }
  State& s = *state_;
  if (!r.read_into(ByteView(s.server_random, 32))) [[unlikely]] return fail("the License Request is too short");
  // ProductInfo: dwVersion, then the company name and the product ID (counted, UTF-16).
  r.le32();
  r.skip(r.le32());
  r.skip(r.le32());
  ConstByteView exchange, certificate;
  if (!read_blob(r, &exchange) || !read_blob(r, &certificate)) [[unlikely]] return fail("the License Request is too short");
  bool rsa = false;
  for (ByteReader e(exchange); e.remaining() >= 4;) rsa |= e.le32() == kKeyExchangeRsa;
  if (!rsa) [[unlikely]] return fail("the server offers no key exchange this program knows");
  // (The scope list follows; a client names no scope in its request, so it is not needed.)

  // The licence server's RSA key: a proprietary certificate (version 1), or an X.509 chain whose last certificate holds it (version 2).
  uint8_t modulus_be[kMaxModulusBytes], exponent_be[4];
  uint32_t modulus_bytes = 0;
  ByteReader c(certificate);
  const uint32_t version = c.le32() & 0x7FFFFFFF;
  if (!c.ok()) [[unlikely]] return fail("the server did not send its licensing key");
  if (version == 1) {
    // dwSigAlgId, dwKeyAlgId, then the RSA public key blob. The signature after it is made with a key Microsoft published, so it proves
    // nothing about the server and is not checked (the connection is already protected by TLS).
    c.le32();
    c.le32();
    const uint16_t blob_type = c.le16();
    ByteReader key(c.take(c.le16()));
    const uint32_t magic = key.le32(), key_length = key.le32(), bits = key.le32();
    key.le32();
    const uint32_t exponent = key.le32();
    if (!c.ok() || !key.ok() || blob_type != kBlobRsaKey || magic != 0x31415352 || key_length < 8 + 64 || key_length - 8 > kMaxModulusBytes ||
        bits / 8 != key_length - 8 || exponent == 0) [[unlikely]]
      return fail("the server's licensing key is not valid");
    modulus_bytes = key_length - 8;
    const ConstByteView modulus_le = key.take(modulus_bytes);
    if (!key.ok()) [[unlikely]] return fail("the server's licensing key is not valid");
    for (uint32_t i = 0; i < modulus_bytes; ++i) modulus_be[i] = modulus_le[modulus_bytes - 1 - i];
    for (int i = 0; i < 4; ++i) exponent_be[i] = static_cast<uint8_t>(exponent >> (24 - 8 * i));
  } else if (version == 2) {
    const uint32_t count = c.le32();
    if (!c.ok() || count == 0 || count > 16) [[unlikely]] return fail("the server's licensing certificates are not valid");
    ConstByteView leaf;
    for (uint32_t i = 0; i < count; ++i) leaf = c.take(c.le32());
    crypto::Certificate cert;
    if (!c.ok() || crypto::parse_certificate(leaf, &cert) != crypto::CertStatus::Ok || cert.key_type != crypto::KeyType::Rsa) [[unlikely]]
      return fail("the server's licensing certificate is not valid");
    ConstByteView m = cert.rsa_modulus, e = cert.rsa_exponent;
    while (m.size() && m[0] == 0) m = m.subview(1);
    while (e.size() && e[0] == 0) e = e.subview(1);
    if (m.size() < 64 || m.size() > kMaxModulusBytes || e.size() == 0 || e.size() > 4) [[unlikely]] return fail("the server's licensing key is not valid");
    modulus_bytes = static_cast<uint32_t>(m.size());
    for (uint32_t i = 0; i < modulus_bytes; ++i) modulus_be[i] = m[i];
    for (int i = 0; i < 4; ++i) exponent_be[i] = 0;
    for (uint64_t i = 0; i < e.size(); ++i) exponent_be[4 - e.size() + i] = e[i];
  } else {
    return fail("the server did not send its licensing key");
  }

  if (!random_.fill(ByteView(s.client_random, 32)) || !random_.fill(ByteView(s.premaster, 48))) [[unlikely]] return fail("no random numbers");
  derive_keys(s.premaster, s.client_random, s.server_random, s.mac_salt, s.licensing_key);
  s.have_keys = true;

  // The premaster secret, encrypted as MS-RDPBCGR 5.3.4.1 does it: a little-endian number raised to the exponent, written little-endian
  // and followed by 8 zero bytes.
  uint8_t message[kMaxModulusBytes], encrypted[kMaxModulusBytes];
  for (uint32_t i = 0; i < modulus_bytes; ++i) message[i] = 0;
  for (uint32_t i = 0; i < 48; ++i) message[modulus_bytes - 1 - i] = s.premaster[i];
  const bool encrypted_ok = crypto::rsa_encrypt(crypto::RsaEncryption::None, crypto::HashKind::Sha1, ConstByteView(), ConstByteView(modulus_be, modulus_bytes),
                                                ConstByteView(exponent_be, 4), ConstByteView(message, modulus_bytes), random_, ByteView(encrypted, modulus_bytes));
  wipe(message, sizeof message);
  if (!encrypted_ok) [[unlikely]] return fail("the premaster secret could not be encrypted with the server's key");
  ByteBuffer secret(allocator_);
  bool ok = true;
  for (uint32_t i = 0; i < modulus_bytes; ++i) ok = ok && secret.put8(encrypted[modulus_bytes - 1 - i]);
  ok = ok && secret.put_zeros(8);

  ByteBuffer& m = s.last;
  m.clear();
  ok = ok && m.put8(kNewLicenseRequest) && m.put8(kPreambleVersion3 | kExtendedErrors) && m.put16(0) && m.put32(kKeyExchangeRsa) && m.put32(kPlatformId) &&
       m.append(ConstByteView(s.client_random, 32)) && put_blob(&m, kBlobRandom, secret.view()) && put_ansi_blob(&m, kBlobUserName, user_.view()) &&
       put_ansi_blob(&m, kBlobMachineName, machine_.view());
  if (!ok || m.size() > 0xFFFF) [[unlikely]] return fail("out of memory");
  const uint32_t total = static_cast<uint32_t>(m.size());
  m.writable_view()[2] = static_cast<uint8_t>(total);
  m.writable_view()[3] = static_cast<uint8_t>(total >> 8);
  if (!out->append(m.view())) [[unlikely]] return fail("out of memory");
  return Result::Continue;
}

RdpLicensing::Result RdpLicensing::on_platform_challenge(ConstByteView body, ByteBuffer* out) {
  if (!state_ || !state_->have_keys) [[unlikely]] return fail("the server sent a Platform Challenge before a License Request");
  State& s = *state_;
  ByteReader r(body);
  r.le32();   // ConnectFlags
  ConstByteView encrypted;
  if (!read_blob(r, &encrypted)) [[unlikely]] return fail("the Platform Challenge is too short");
  const ConstByteView mac_data = r.take(16);
  if (!r.ok() || encrypted.size() > 0xFF00) [[unlikely]] return fail("the Platform Challenge is too short");

  ByteBuffer challenge(allocator_);
  crypto::Rc4 rc4;
  if (!challenge.append(encrypted) || !rc4.set_key(ConstByteView(s.licensing_key, 16))) [[unlikely]] return fail("out of memory");
  rc4.apply(challenge.writable_view());
  uint8_t check[16];
  mac(s.mac_salt, challenge.view(), check);
  if (!crypto::equal_constant_time(check, mac_data.data(), 16)) [[unlikely]] return fail("the server's Platform Challenge failed its integrity check");

  // PLATFORM_CHALLENGE_RESPONSE_DATA (wVersion 1.0, WIN32_PLATFORMCHALLENGE_TYPE, LICENSE_DETAIL_DETAIL) and the client's hardware ID, each
  // encrypted with a fresh key stream; the MAC covers both in the clear.
  ByteBuffer response(allocator_), hardware(allocator_), both(allocator_);
  bool ok = response.put16(0x0100) && response.put16(0x0100) && response.put16(0x0003) && response.put16(static_cast<uint32_t>(challenge.size())) &&
            response.append(challenge.view());
  uint8_t id[16];
  ok = ok && random_.fill(ByteView(id, 16)) && hardware.put32(kPlatformId) && hardware.append(ConstByteView(id, 16));
  ok = ok && both.append(response.view()) && both.append(hardware.view());
  if (!ok) [[unlikely]] return fail("out of memory");
  uint8_t response_mac[16];
  mac(s.mac_salt, both.view(), response_mac);
  crypto::Rc4 a, b;
  if (!a.set_key(ConstByteView(s.licensing_key, 16)) || !b.set_key(ConstByteView(s.licensing_key, 16))) [[unlikely]] return fail("out of memory");
  a.apply(response.writable_view());
  b.apply(hardware.writable_view());

  ByteBuffer& m = s.last;
  m.clear();
  ok = m.put8(kPlatformChallengeResponse) && m.put8(kPreambleVersion3 | kExtendedErrors) && m.put16(0) && put_blob(&m, kBlobEncryptedData, response.view()) &&
       put_blob(&m, kBlobEncryptedData, hardware.view()) && m.append(ConstByteView(response_mac, 16));
  if (!ok || m.size() > 0xFFFF) [[unlikely]] return fail("out of memory");
  const uint32_t total = static_cast<uint32_t>(m.size());
  m.writable_view()[2] = static_cast<uint8_t>(total);
  m.writable_view()[3] = static_cast<uint8_t>(total >> 8);
  if (!out->append(m.view())) [[unlikely]] return fail("out of memory");
  return Result::Continue;
}

RdpLicensing::Result RdpLicensing::on_new_license(ConstByteView body) {
  if (!state_ || !state_->have_keys) [[unlikely]] return fail("the server sent a licence before a License Request");
  State& s = *state_;
  ByteReader r(body);
  ConstByteView encrypted;
  if (!read_blob(r, &encrypted)) [[unlikely]] return fail("the licence is too short");
  const ConstByteView mac_data = r.take(16);
  if (!r.ok()) [[unlikely]] return fail("the licence is too short");
  ByteBuffer info(allocator_);
  crypto::Rc4 rc4;
  if (!info.append(encrypted) || !rc4.set_key(ConstByteView(s.licensing_key, 16))) [[unlikely]] return fail("out of memory");
  rc4.apply(info.writable_view());
  uint8_t check[16];
  mac(s.mac_salt, info.view(), check);
  if (!crypto::equal_constant_time(check, mac_data.data(), 16)) [[unlikely]] return fail("the licence failed its integrity check");
  // NEW_LICENSE_INFO: dwVersion, then the scope, the company name, the product ID and the licence itself, each counted.
  ByteReader l(info.view());
  l.le32();
  for (int i = 0; i < 4; ++i) l.skip(l.le32());
  if (!l.ok()) [[unlikely]] return fail("the licence is not valid");
  state_ = UniquePointer<State>();
  return Result::Done;
}

RdpLicensing::Result RdpLicensing::on_error_alert(ConstByteView body, ByteBuffer* out) {
  ByteReader r(body);
  const uint32_t code = r.le32();
  const uint32_t transition = r.le32();
  if (!r.ok()) [[unlikely]] return fail("the licensing error message is too short");
  if (code == kStatusValidClient) return Result::Done;
  switch (transition) {
    case kTransitionNone:   // (the server lets the session go on: in a grace period, or with no licence server it can reach)
      return Result::Done;
    case kTransitionResetToStart:   // (a new License Request follows)
      state_ = UniquePointer<State>();
      return Result::Continue;
    case kTransitionResend:
      if (!state_ || state_->last.size() == 0) [[unlikely]] return fail("the server asked for a licensing message that was never sent");
      if (!out->append(state_->last.view())) [[unlikely]] return fail("out of memory");
      return Result::Continue;
    case kTransitionTotalAbort:
    default:
      break;
  }
  switch (code) {
    case 0x01: return fail("the server's licensing certificate is not valid");
    case 0x02: return fail("the server has no licence for this computer");
    case 0x03: return fail("the licensing messages failed their integrity check");
    case 0x04: return fail("the licence's scope is not valid");
    case 0x06: return fail("the server cannot reach a licence server");
    case 0x08: return fail("the server does not accept this client's licence");
    case 0x0B: return fail("the licence is for another product");
    case 0x0C: return fail("a licensing message had the wrong length");
    default: return fail("the server refused to license this connection");
  }
}

}  // namespace network::remote::rdp
