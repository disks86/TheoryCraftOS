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

#include "Network/Smb/Ntlm.hpp"
#include "Crypto/Crypto.hpp"
#include "Utility/Utf16.hpp"

namespace network {

namespace {

constexpr uint32_t kUnicode = 0x00000001, kRequestTarget = 0x00000004, kSign = 0x00000010, kSeal = 0x00000020, kNtlm = 0x00000200, kAnonymous = 0x00000800,
                   kAlwaysSign = 0x00008000, kExtendedSecurity = 0x00080000, kTargetInfo = 0x00800000, kVersion = 0x02000000, k128 = 0x20000000,
                   kKeyExchange = 0x40000000, k56 = 0x80000000u;
// The version field (MS-NLMP 2.2.2.10) sent with NTLMSSP_NEGOTIATE_VERSION: Windows 7 SP1's numbers, NTLM revision 15 - what servers expect
// of a CredSSP client (it is informational only).
constexpr uint8_t kVersionField[8] = {6, 1, 0xB1, 0x1D, 0, 0, 0, 15};

void secure_zero(uint8_t* p, uint64_t n) {
  for (uint64_t i = 0; i < n; ++i) __atomic_store_n(&p[i], uint8_t{0}, __ATOMIC_RELAXED);
}
constexpr uint32_t kAvEol = 0, kAvFlags = 6, kAvTimestamp = 7, kAvTargetName = 9, kAvChannelBindings = 10;

uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t{p[3]} << 24); }
uint32_t le16(const uint8_t* p) { return static_cast<uint32_t>(p[0] | (p[1] << 8)); }

void put_field(ByteBuffer* b, uint64_t length, uint64_t offset) {
  b->put16(static_cast<uint32_t>(length));
  b->put16(static_cast<uint32_t>(length));
  b->put32(static_cast<uint32_t>(offset));
}

char upper(char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; }

}  // namespace

// --- NtlmSecurity ---------------------------------------------------------------------------------------------------------------------

namespace {

void derive(const uint8_t* key, uint32_t key_length, const char* magic, uint8_t out[16]) {
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(ConstByteView(key, key_length));
  uint64_t length = 0;
  while (magic[length]) ++length;
  md5.update(ConstByteView(reinterpret_cast<const uint8_t*>(magic), length + 1));   // (the constant's terminating zero is part of it)
  md5.finish(out);
}

}  // namespace

void NtlmSecurity::sign_key(const uint8_t exported_session_key[16], bool client_to_server, uint8_t out[16]) {
  derive(exported_session_key, 16,
         client_to_server ? "session key to client-to-server signing key magic constant" : "session key to server-to-client signing key magic constant", out);
}

void NtlmSecurity::seal_key(const uint8_t exported_session_key[16], bool client_to_server, uint32_t key_bits, uint8_t out[16]) {
  const uint32_t length = key_bits >= 128 ? 16 : key_bits >= 56 ? 7 : 5;
  derive(exported_session_key, length,
         client_to_server ? "session key to client-to-server sealing key magic constant" : "session key to server-to-client sealing key magic constant", out);
}

void NtlmSecurity::start(const uint8_t exported_session_key[16], bool client, bool key_exchange, uint32_t key_bits) {
  wipe();
  uint8_t seal_in_key[16];
  sign_key(exported_session_key, client, sign_out_);
  sign_key(exported_session_key, !client, sign_in_);
  seal_key(exported_session_key, client, key_bits, seal_out_key_);
  seal_key(exported_session_key, !client, key_bits, seal_in_key);
  const bool keyed = seal_out_.set_key(ConstByteView(seal_out_key_, 16)) && seal_in_.set_key(ConstByteView(seal_in_key, 16));
  secure_zero(seal_in_key, 16);
  key_exchange_ = key_exchange;
  active_ = keyed;
}

void NtlmSecurity::wipe() {
  secure_zero(sign_out_, 16);
  secure_zero(sign_in_, 16);
  secure_zero(seal_out_key_, 16);
  seal_out_.wipe();
  seal_in_.wipe();
  sequence_out_ = sequence_in_ = 0;
  active_ = false;
}

namespace {

// MAC (MS-NLMP 3.4.4.2, extended session security): version 1, the first 8 bytes of HMAC-MD5(SigningKey, SeqNum || Message) (encrypted with
// the sealing key's RC4 state when keys were exchanged), SeqNum.
bool make_signature(const uint8_t sign_key[16], crypto::Rc4& rc4, bool key_exchange, uint32_t sequence, ConstByteView message, uint8_t out[16]) {
  const uint8_t seq[4] = {static_cast<uint8_t>(sequence), static_cast<uint8_t>(sequence >> 8), static_cast<uint8_t>(sequence >> 16), static_cast<uint8_t>(sequence >> 24)};
  uint8_t key_pad[64] = {}, inner[16], digest[16];
  // HMAC-MD5 over the two pieces without joining them: H((K ^ opad) || H((K ^ ipad) || seq || message)).
  for (int i = 0; i < 16; ++i) key_pad[i] = sign_key[i];
  uint8_t pad[64];
  for (int i = 0; i < 64; ++i) pad[i] = static_cast<uint8_t>(key_pad[i] ^ 0x36);
  crypto::Hasher h(crypto::HashKind::Md5);
  h.update(ConstByteView(pad, 64));
  h.update(ConstByteView(seq, 4));
  h.update(message);
  h.finish(inner);
  for (int i = 0; i < 64; ++i) pad[i] = static_cast<uint8_t>(key_pad[i] ^ 0x5C);
  h.update(ConstByteView(pad, 64));
  h.update(ConstByteView(inner, 16));
  h.finish(digest);
  secure_zero(key_pad, 64);
  secure_zero(pad, 64);
  out[0] = 1;
  out[1] = out[2] = out[3] = 0;
  for (int i = 0; i < 8; ++i) out[4 + i] = digest[i];
  if (key_exchange) rc4.apply(ByteView(out + 4, 8));
  for (int i = 0; i < 4; ++i) out[12 + i] = seq[i];
  return true;
}

}  // namespace

bool NtlmSecurity::seal(ConstByteView message, ByteBuffer* out) {
  if (!active_) [[unlikely]] return false;
  const uint64_t at = out->size();
  if (!out->append_unwritten(kSignatureSize + message.size())) [[unlikely]] return false;
  ByteView place = out->writable_view().subview(at);
  // The message is encrypted first; the checksum (of the plain message) is then encrypted with the key stream that follows.
  if (!seal_out_.apply(message, place.subview(kSignatureSize))) [[unlikely]] return false;
  uint8_t signature[16];
  make_signature(sign_out_, seal_out_, key_exchange_, sequence_out_++, message, signature);
  (void)place.copy_from(ConstByteView(signature, 16));
  return true;
}

bool NtlmSecurity::unseal(ConstByteView sealed, ByteBuffer* out) {
  if (!active_ || sealed.size() < kSignatureSize) [[unlikely]] return false;
  const uint64_t at = out->size();
  const uint64_t length = sealed.size() - kSignatureSize;
  if (!out->append_unwritten(length)) [[unlikely]] return false;
  ByteView message = out->writable_view().subview(at, length);
  if (!seal_in_.apply(sealed.subview(kSignatureSize), message)) [[unlikely]] return false;
  uint8_t expected[16];
  make_signature(sign_in_, seal_in_, key_exchange_, sequence_in_++, message, expected);
  if (!crypto::equal_constant_time(expected, sealed.data(), 16)) [[unlikely]] {
    secure_zero(message.data(), message.size());
    out->truncate(at);
    return false;
  }
  return true;
}

bool NtlmSecurity::sign(ConstByteView message, ByteBuffer* out) {
  if (!active_) [[unlikely]] return false;
  uint8_t signature[16];
  make_signature(sign_out_, seal_out_, key_exchange_, sequence_out_++, message, signature);
  return out->append(ConstByteView(signature, 16));
}

bool NtlmSecurity::verify(ConstByteView message, ConstByteView signature) {
  if (!active_ || signature.size() != kSignatureSize) [[unlikely]] return false;
  uint8_t expected[16];
  make_signature(sign_in_, seal_in_, key_exchange_, sequence_in_++, message, expected);
  return crypto::equal_constant_time(expected, signature.data(), 16);
}

// --- NtlmClient -------------------------------------------------------------------------------------------------------------------------

NtlmClient::~NtlmClient() { secure_zero(session_key_, 16); }

bool channel_binding_hash(allocators::IAllocator& allocator, StringView type, ConstByteView data, uint8_t out[16]) {
  ByteBuffer bindings(allocator);
  if (!bindings.put_zeros(16) /* no addresses: each a type and a length */ || !bindings.put32(static_cast<uint32_t>(type.size() + 1 + data.size())) || !bindings.append(type.bytes()) ||
      !bindings.put8(':') || !bindings.append(data)) [[unlikely]]
    return false;
  crypto::hash(crypto::HashKind::Md5, bindings.view(), out);
  return true;
}

bool NtlmClient::negotiate(ByteBuffer* out) {
  negotiate_.clear();
  uint32_t flags = kUnicode | kRequestTarget | kSign | kNtlm | kAlwaysSign | kExtendedSecurity | kTargetInfo | k128 | k56;
  if (confidential_) flags |= kSeal | kKeyExchange | kVersion;
  const uint32_t header = confidential_ ? 40 : 32;
  bool ok = negotiate_.append(ConstByteView(reinterpret_cast<const uint8_t*>("NTLMSSP"), 8)) && negotiate_.put32(1) && negotiate_.put32(flags);
  ok = ok && negotiate_.put_zeros(16);   // no domain, no workstation: their fields are empty and point at the end of the header
  if (confidential_) ok = ok && negotiate_.append(ConstByteView(kVersionField, 8));
  if (!ok) [[unlikely]] return false;
  negotiate_.patch32(20, header);
  negotiate_.patch32(28, header);
  return out->append(negotiate_.view());
}

bool NtlmClient::ntowf_v2(allocators::IAllocator& allocator, const NtlmCredentials& credentials, uint8_t out[16]) {
  ByteBuffer password(allocator), identity(allocator);
  if (!util::append_utf16le(&password, credentials.password)) [[unlikely]] return false;
  uint8_t hash[16];
  crypto::md4(password.view(), hash);
  String name(allocator);
  for (char c : credentials.user) name.push_back(upper(c));
  if (!util::append_utf16le(&identity, name.view()) || !util::append_utf16le(&identity, credentials.domain)) [[unlikely]] return false;
  crypto::hmac(crypto::HashKind::Md5, ConstByteView(hash, 16), identity.view(), out);
  return true;
}

bool NtlmClient::ntlm_v2_response(allocators::IAllocator& allocator, const uint8_t ntowf[16], const uint8_t server_challenge[8], const uint8_t client_challenge[8],
                                  uint64_t filetime, ConstByteView target_info, ByteBuffer* out, uint8_t session_base_key[16]) {
  // The blob: 01 01 0000 00000000, the time, the client's challenge, 00000000, the target info, 00000000.
  ByteBuffer blob(allocator);
  bool ok = blob.put8(1) && blob.put8(1) && blob.put_zeros(6) && blob.put32(static_cast<uint32_t>(filetime)) && blob.put32(static_cast<uint32_t>(filetime >> 32)) &&
            blob.append(ConstByteView(client_challenge, 8)) && blob.put_zeros(4) && blob.append(target_info) && blob.put_zeros(4);
  if (!ok) return false;
  // proof = HMAC-MD5(NTOWFv2, server challenge || blob)
  ByteBuffer input(allocator);
  if (!input.append(ConstByteView(server_challenge, 8)) || !input.append(blob.view())) [[unlikely]] return false;
  uint8_t proof[16];
  crypto::hmac(crypto::HashKind::Md5, ConstByteView(ntowf, 16), input.view(), proof);
  crypto::hmac(crypto::HashKind::Md5, ConstByteView(ntowf, 16), ConstByteView(proof, 16), session_base_key);
  return out->append(ConstByteView(proof, 16)) && out->append(blob.view());
}

bool NtlmClient::authenticate(ConstByteView challenge, const NtlmCredentials& credentials, StringView workstation, uint64_t now_filetime, crypto::IRandom& random,
                              ByteBuffer* out) {
  have_key_ = false;
  security_.wipe();
  // The server's CHALLENGE_MESSAGE.
  if (challenge.size() < 48 || __builtin_memcmp(challenge.data(), "NTLMSSP", 8) != 0 || le32(challenge.data() + 8) != 2) return false;
  const uint8_t* c = challenge.data();
  const uint32_t server_flags = le32(c + 20);
  const uint8_t* server_challenge = c + 24;
  const uint32_t info_length = le16(c + 40), info_offset = le32(c + 44);
  ConstByteView target_info;
  if (info_length) {
    if (uint64_t{info_offset} + info_length > challenge.size()) [[unlikely]] return false;
    target_info = challenge.subview(info_offset, info_length);
  }
  if (!(server_flags & kUnicode)) return false;   // OEM-only servers are not supported

  // The target info the response is bound to: the server's pairs, with "this message has a MIC" added to the flags pair - when the server gave a
  // time, which is what makes the MIC mandatory.
  uint64_t server_time = 0;
  bool have_time = false;
  ByteBuffer pairs(allocator_);
  bool flags_pair_seen = false;
  for (uint64_t at = 0; at + 4 <= target_info.size();) {
    const uint32_t id = le16(target_info.data() + at), length = le16(target_info.data() + at + 2);
    if (at + 4 + length > target_info.size()) [[unlikely]] return false;
    const uint8_t* value = target_info.data() + at + 4;
    if (id == kAvEol) break;
    if (id == kAvTimestamp && length == 8) {
      server_time = uint64_t{le32(value)} | (uint64_t{le32(value + 4)} << 32);
      have_time = true;
    }
    if (id == kAvFlags && length == 4 && !credentials.anonymous()) {
      flags_pair_seen = true;
      if (!pairs.put16(id) || !pairs.put16(4) || !pairs.put32(le32(value) | 2)) return false;
    } else if (!pairs.append(target_info.subview(at, 4 + length))) [[unlikely]] {
      return false;
    }
    at += 4 + length;
  }
  if (have_time && !flags_pair_seen && !credentials.anonymous() && (!pairs.put16(kAvFlags) || !pairs.put16(4) || !pairs.put32(2))) return false;
  if (!target_info.empty() && !credentials.anonymous() && !service_.empty()) {
    ByteBuffer name(allocator_);
    if (!util::append_utf16le(&name, service_) || name.size() > 0xFFFF || !pairs.put16(kAvTargetName) || !pairs.put16(static_cast<uint16_t>(name.size())) || !pairs.append(name.view())) [[unlikely]]
      return false;
  }
  if (!target_info.empty() && !credentials.anonymous() && channel_binding_.size() == 16 && (!pairs.put16(kAvChannelBindings) || !pairs.put16(16) || !pairs.append(channel_binding_))) [[unlikely]]
    return false;
  if (!pairs.put_zeros(4)) [[unlikely]] return false;   // MsvAvEOL

  uint32_t wanted = kUnicode | kRequestTarget | kSign | kNtlm | kAlwaysSign | kExtendedSecurity | kTargetInfo | k128 | k56;
  if (confidential_) wanted |= kSeal | kKeyExchange | kVersion;
  uint32_t flags = (server_flags & wanted) | kUnicode;
  if (credentials.anonymous()) flags &= ~(kKeyExchange | kSeal);
  ByteBuffer domain(allocator_), user(allocator_), host(allocator_), lm(allocator_), nt(allocator_);
  if (!util::append_utf16le(&domain, credentials.domain) || !util::append_utf16le(&user, credentials.user) || !util::append_utf16le(&host, workstation)) [[unlikely]] return false;
  uint8_t base_key[16] = {}, exported[16] = {};
  ByteBuffer encrypted_key(allocator_);
  if (credentials.anonymous()) {
    flags |= kAnonymous;
    if (!lm.put8(0)) return false;   // a single zero byte, and no NT response
  } else {
    uint8_t ntowf[16], client_challenge[8];
    if (!ntowf_v2(allocator_, credentials, ntowf) || !random.fill(ByteView(client_challenge, 8))) return false;
    if (!ntlm_v2_response(allocator_, ntowf, server_challenge, client_challenge, have_time ? server_time : now_filetime, pairs.view(), &nt, base_key)) return false;
    if (have_time) {
      if (!lm.put_zeros(24)) [[unlikely]] return false;
    } else {   // LMv2: HMAC-MD5(NTOWFv2, server challenge || client challenge) and the client challenge
      uint8_t both[16], mac[16];
      __builtin_memcpy(both, server_challenge, 8);
      __builtin_memcpy(both + 8, client_challenge, 8);
      crypto::hmac(crypto::HashKind::Md5, ConstByteView(ntowf, 16), ConstByteView(both, 16), mac);
      if (!lm.append(ConstByteView(mac, 16)) || !lm.append(ConstByteView(client_challenge, 8))) [[unlikely]] return false;
    }
    secure_zero(ntowf, 16);
    __builtin_memcpy(exported, base_key, 16);
    if (flags & kKeyExchange) {   // a random exported session key, sent encrypted under the key exchange key (NTLMv2: the session base key)
      crypto::Rc4 rc4;
      if (!random.fill(ByteView(exported, 16)) || !rc4.set_key(ConstByteView(base_key, 16)) || !encrypted_key.append_unwritten(16)) [[unlikely]] return false;
      if (!rc4.apply(ConstByteView(exported, 16), encrypted_key.writable_view())) [[unlikely]] return false;
    }
  }

  // The AUTHENTICATE_MESSAGE: an 88 byte header (with room for the MIC), then domain, user, workstation, LM, NT and the encrypted session key
  // (only with key exchange).
  ByteBuffer message(allocator_);
  uint64_t offset = 88;
  bool ok = message.append(ConstByteView(reinterpret_cast<const uint8_t*>("NTLMSSP"), 8)) && message.put32(3);
  put_field(&message, lm.size(), offset + domain.size() + user.size() + host.size());
  put_field(&message, nt.size(), offset + domain.size() + user.size() + host.size() + lm.size());
  put_field(&message, domain.size(), offset);
  put_field(&message, user.size(), offset + domain.size());
  put_field(&message, host.size(), offset + domain.size() + user.size());
  put_field(&message, encrypted_key.size(), offset + domain.size() + user.size() + host.size() + lm.size() + nt.size());
  ok = ok && message.put32(flags);
  ok = ok && ((flags & kVersion) ? message.append(ConstByteView(kVersionField, 8)) : message.put_zeros(8));
  ok = ok && message.put_zeros(16) /* the MIC, filled in below */;
  ok = ok && message.append(domain.view()) && message.append(user.view()) && message.append(host.view()) && message.append(lm.view()) && message.append(nt.view()) &&
       message.append(encrypted_key.view());
  secure_zero(base_key, 16);
  flags_ = flags;
  if (!ok) [[unlikely]] return false;
  if (!credentials.anonymous()) {
    __builtin_memcpy(session_key_, exported, 16);   // (without key exchange the exported session key is the base key)
    secure_zero(exported, 16);
    have_key_ = true;
    if (flags & kSeal) security_.start(session_key_, true, (flags & kKeyExchange) != 0, (flags & k128) ? 128 : (flags & k56) ? 56 : 40);
    if (have_time) {   // MIC = HMAC-MD5(session key, negotiate || challenge || authenticate with a zero MIC)
      ByteBuffer all(allocator_);
      if (!all.append(negotiate_.view()) || !all.append(challenge) || !all.append(message.view())) [[unlikely]] return false;
      uint8_t mic[16];
      crypto::hmac(crypto::HashKind::Md5, ConstByteView(session_key_, 16), all.view(), mic);
      for (int i = 0; i < 16; ++i) message.patch8(72 + i, mic[i]);
    }
  }
  return out->append(message.view());
}

}  // namespace network
