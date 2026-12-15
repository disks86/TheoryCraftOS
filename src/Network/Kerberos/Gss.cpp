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

#include "Network/Kerberos/Gss.hpp"
#include "Crypto/Rc4.hpp"

namespace network::kerberos {

const uint8_t kOidKrb5[11] = {0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x12, 0x01, 0x02, 0x02};
const uint8_t kOidMsKrb5[11] = {0x06, 0x09, 0x2A, 0x86, 0x48, 0x82, 0xF7, 0x12, 0x01, 0x02, 0x02};
const uint8_t kOidNtlm[12] = {0x06, 0x0A, 0x2B, 0x06, 0x01, 0x04, 0x01, 0x82, 0x37, 0x02, 0x02, 0x0A};
const uint8_t kOidSpnego[8] = {0x06, 0x06, 0x2B, 0x06, 0x01, 0x05, 0x05, 0x02};

namespace {

// RFC 4121 4.2.2 key usages and token flags.
constexpr uint32_t kAcceptorSeal = 22, kAcceptorSign = 23, kInitiatorSeal = 24, kInitiatorSign = 25;
constexpr uint8_t kSentByAcceptor = 0x01, kSealed = 0x02, kAcceptorSubkey = 0x04;
constexpr uint32_t kRrcSealed = 28;   // what Windows sends: the encrypted header copy (16) and the HMAC (12) rotated to the front

void secure_zero(ByteView bytes) {
  for (uint8_t& b : bytes) __atomic_store_n(&b, uint8_t{0}, __ATOMIC_RELAXED);
}

void put_be64(ByteView out, uint64_t v) {
  for (uint32_t i = 0; i < 8; ++i) out[i] = uint8_t(v >> (56 - 8 * i));
}
uint64_t get_be64(ConstByteView in) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < 8; ++i) v = (v << 8) | in[i];
  return v;
}

// Rotates `data` left by `count` bytes (undoing a rotation right by it), through a copy.
bool rotate_left(allocators::IAllocator& allocator, ByteView data, uint64_t count) {
  if (data.empty()) return true;
  count %= data.size();
  if (count == 0) return true;
  ByteBuffer copy(allocator);
  if (!copy.append(ConstByteView(data))) [[unlikely]] return false;
  const ConstByteView c = copy.view();
  (void)data.copy_from(c.subview(count));
  (void)data.subview(data.size() - count).copy_from(c.first(count));
  secure_zero(copy.writable_view());
  return true;
}

void hmac_md5(ConstByteView key, ConstByteView data, uint8_t out[16]) { crypto::hmac(crypto::HashKind::Md5, key, data, out); }

// RFC 4757 7: the keys of the rc4-hmac tokens.
void rc4_ksign(const Key& key, uint8_t out[16]) {
  static constexpr uint8_t kSignatureKey[] = {'s', 'i', 'g', 'n', 'a', 't', 'u', 'r', 'e', 'k', 'e', 'y', 0};
  hmac_md5(key.view(), ConstByteView(kSignatureKey), out);
}
// HMAC-MD5(HMAC-MD5(key, 0 as four bytes), data): Kseq (data: the checksum) and Kcrypt (key: Klocal, data: the sequence number).
void rc4_derive(ConstByteView key, ConstByteView data, uint8_t out[16]) {
  const uint8_t zero[4] = {};
  uint8_t t[16];
  hmac_md5(key, ConstByteView(zero), t);
  hmac_md5(ConstByteView(t), data, out);
  secure_zero(ByteView(t));
}
// The 8-byte checksum: HMAC-MD5(Ksign, MD5(usage | header | parts...)).
void rc4_checksum(const Key& key, uint32_t usage, ConstByteView header, ConstByteView a, ConstByteView b, uint8_t out[8]) {
  uint8_t ksign[16], digest[16], mac[16];
  rc4_ksign(key, ksign);
  const uint8_t u[4] = {uint8_t(usage), uint8_t(usage >> 8), uint8_t(usage >> 16), uint8_t(usage >> 24)};
  crypto::Hasher md5(crypto::HashKind::Md5);
  md5.update(ConstByteView(u));
  md5.update(header);
  md5.update(a);
  md5.update(b);
  md5.finish(digest);
  hmac_md5(ConstByteView(ksign), ConstByteView(digest), mac);
  (void)ArrayView<uint8_t>(out, 8).copy_from(ConstByteView(mac).first(8));
  secure_zero(ByteView(ksign));
}

}  // namespace

// --- Framing ---

bool gss_frame(ConstByteView oid, ConstByteView inner, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t app = w.begin(der::application(0));
  w.raw(oid);
  w.raw(inner);
  w.end(app);
  return w.ok();
}

bool gss_unframe(ConstByteView token, ConstByteView* oid, ConstByteView* inner) {
  DerReader whole(token);
  ConstByteView content;
  if (!whole.expect(der::application(0), &content) || !whole.at_end()) [[unlikely]] return false;
  // The OID, then the mechanism's own bytes (not DER): the rest of the value.
  DerReader r(content);
  uint8_t tag;
  ConstByteView value;
  if (!r.next(&tag, &value, oid) || tag != der::kOid) [[unlikely]] return false;
  *inner = content.subview(oid->size());
  return true;
}

// --- Per-message tokens ---

void GssKerberosSecurity::start(const Key& key, bool initiator, bool acceptor_subkey, uint64_t send_sequence, uint64_t receive_sequence) {
  key_ = key;
  initiator_ = initiator;
  acceptor_subkey_ = acceptor_subkey;
  send_ = send_sequence;
  receive_ = receive_sequence;
  active_ = key.valid();
}

bool GssKerberosSecurity::check_sequence(uint64_t sequence) {
  // CredSSP's messages come in order: each must be the next one (RFC 4121 4.2.6's sequence and replay checking at their strictest).
  if (sequence != receive_) [[unlikely]] return false;
  ++receive_;
  if (rc4()) receive_ &= 0xFFFFFFFFu;
  return true;
}

bool GssKerberosSecurity::wrap(allocators::IAllocator& allocator, crypto::IRandom& random, ConstByteView message, bool confidential, ByteBuffer* out) {
  if (!active_) [[unlikely]] return false;
  if (rc4()) return wrap_rc4(allocator, random, message, confidential, out);
  // RFC 4121 4.2.6.2: TOK_ID 05 04, Flags, Filler FF, EC, RRC, SND_SEQ.
  uint8_t header[16] = {0x05, 0x04, 0, 0xFF};
  header[2] = uint8_t((initiator_ ? 0 : kSentByAcceptor) | (confidential ? kSealed : 0) | (acceptor_subkey_ ? kAcceptorSubkey : 0));
  put_be64(ByteView(header).subview(8, 8), send_);
  const uint64_t at = out->size();
  if (confidential) {
    // E = encrypt(plaintext | filler (EC = 0 bytes) | header with RRC 0), then the header (with RRC) and E rotated right by RRC.
    ByteBuffer plain(allocator);
    if (!plain.append(message) || !plain.append(ConstByteView(header))) [[unlikely]] return false;
    if (!out->append(ConstByteView(header)) ||
        !encrypt(allocator, key_, initiator_ ? kInitiatorSeal : kAcceptorSeal, plain.view(), random, out)) [[unlikely]] {
      secure_zero(plain.writable_view());
      out->truncate(at);
      return false;
    }
    secure_zero(plain.writable_view());
    ByteView token = out->writable_view().subview(at);
    token[6] = uint8_t(kRrcSealed >> 8);
    token[7] = uint8_t(kRrcSealed);
    // Right by RRC is left by (size - RRC).
    ByteView e = token.subview(16);
    if (!rotate_left(allocator, e, e.size() - kRrcSealed % e.size())) [[unlikely]] return false;
  } else {
    // The checksum of plaintext | header (EC and RRC zero); EC then holds the checksum's length.
    const int32_t type = checksum_type_for(key_.etype);
    const uint32_t n = checksum_size(type);
    ByteBuffer signed_data(allocator);
    uint8_t sum[24];
    if (!signed_data.append(message) || !signed_data.append(ConstByteView(header)) ||
        !make_checksum(allocator, key_, type, initiator_ ? kInitiatorSign : kAcceptorSign, signed_data.view(), sum)) [[unlikely]]
      return false;
    header[4] = uint8_t(n >> 8);
    header[5] = uint8_t(n);
    if (!out->append(ConstByteView(header)) || !out->append(message) || !out->append(ConstByteView(sum).first(n))) [[unlikely]] return false;
  }
  ++send_;
  return true;
}

bool GssKerberosSecurity::unwrap(allocators::IAllocator& allocator, ConstByteView token, ByteBuffer* out, bool* confidential) {
  if (!active_) [[unlikely]] return false;
  if (rc4()) return unwrap_rc4(allocator, token, out, confidential);
  if (token.size() < 16 || token[0] != 0x05 || token[1] != 0x04 || token[3] != 0xFF) [[unlikely]] return false;
  const uint8_t flags = token[2];
  // From the other end: the acceptor's bit says which; the subkey bit must be as the context has it.
  if (((flags & kSentByAcceptor) != 0) != initiator_ || ((flags & kAcceptorSubkey) != 0) != acceptor_subkey_ || (flags & ~0x07u)) [[unlikely]] return false;
  const uint32_t ec = (uint32_t(token[4]) << 8) | token[5], rrc = (uint32_t(token[6]) << 8) | token[7];
  const uint64_t sequence = get_be64(token.subview(8, 8));
  const bool sealed = flags & kSealed;
  ByteBuffer body(allocator);
  if (!body.append(token.subview(16))) [[unlikely]] return false;
  const uint64_t at = out->size();
  if (sealed) {
    const uint32_t usage = initiator_ ? kAcceptorSeal : kInitiatorSeal;
    ByteBuffer plain(allocator);
    bool ok = rotate_left(allocator, body.writable_view(), rrc) && decrypt(allocator, key_, usage, body.view(), &plain);
    if (!ok && ec != 0) {
      // Windows rotates by RRC + EC (MS-KILE 3.4.5.4.1): try that too.
      body.clear();
      plain.clear();
      ok = body.append(token.subview(16)) && rotate_left(allocator, body.writable_view(), uint64_t{rrc} + ec) && decrypt(allocator, key_, usage, body.view(), &plain);
    }
    if (!ok) [[unlikely]] return false;
    // plaintext | filler | header copy (RRC 0)
    const ConstByteView p = plain.view();
    if (p.size() < uint64_t{ec} + 16) [[unlikely]] return false;
    const ConstByteView copy = p.subview(p.size() - 16);
    bool same = copy[0] == 0x05 && copy[1] == 0x04 && copy[2] == flags && copy[3] == 0xFF && copy[4] == token[4] && copy[5] == token[5] && copy[6] == 0 && copy[7] == 0;
    for (uint32_t i = 8; i < 16; ++i) same &= copy[i] == token[i];
    if (!same) [[unlikely]] {
      secure_zero(plain.writable_view());
      return false;
    }
    if (!check_sequence(sequence)) [[unlikely]] {
      secure_zero(plain.writable_view());
      return false;
    }
    ok = out->append(p.first(p.size() - 16 - ec));
    secure_zero(plain.writable_view());
    if (!ok) [[unlikely]] return false;
  } else {
    const int32_t type = checksum_type_for(key_.etype);
    const uint32_t n = checksum_size(type);
    if (!rotate_left(allocator, body.writable_view(), rrc) || body.size() < n || ec != n) [[unlikely]] return false;
    const ConstByteView b = body.view(), message = b.first(b.size() - n), sum = b.subview(b.size() - n);
    uint8_t header[16];
    (void)ByteView(header).copy_from(token.first(16));
    header[4] = header[5] = header[6] = header[7] = 0;
    ByteBuffer signed_data(allocator);
    if (!signed_data.append(message) || !signed_data.append(ConstByteView(header))) [[unlikely]] return false;
    if (!verify_checksum(allocator, key_, type, initiator_ ? kAcceptorSign : kInitiatorSign, signed_data.view(), sum) || !check_sequence(sequence)) [[unlikely]]
      return false;
    if (!out->append(message)) [[unlikely]] {
      out->truncate(at);
      return false;
    }
  }
  if (confidential) *confidential = sealed;
  return true;
}

bool GssKerberosSecurity::get_mic(allocators::IAllocator& allocator, ConstByteView message, ByteBuffer* out) {
  if (!active_) [[unlikely]] return false;
  if (rc4()) return mic_rc4(message, out);
  // RFC 4121 4.2.6.1: TOK_ID 04 04, Flags, five FF, SND_SEQ; the checksum of message | header.
  uint8_t header[16] = {0x04, 0x04, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  header[2] = uint8_t((initiator_ ? 0 : kSentByAcceptor) | (acceptor_subkey_ ? kAcceptorSubkey : 0));
  put_be64(ByteView(header).subview(8, 8), send_);
  const int32_t type = checksum_type_for(key_.etype);
  ByteBuffer data(allocator);
  uint8_t sum[24];
  if (!data.append(message) || !data.append(ConstByteView(header)) ||
      !make_checksum(allocator, key_, type, initiator_ ? kInitiatorSign : kAcceptorSign, data.view(), sum)) [[unlikely]]
    return false;
  if (!out->append(ConstByteView(header)) || !out->append(ConstByteView(sum).first(checksum_size(type)))) [[unlikely]] return false;
  ++send_;
  return true;
}

bool GssKerberosSecurity::verify_mic(allocators::IAllocator& allocator, ConstByteView message, ConstByteView token) {
  if (!active_) [[unlikely]] return false;
  if (rc4()) return verify_mic_rc4(message, token);
  const int32_t type = checksum_type_for(key_.etype);
  const uint32_t n = checksum_size(type);
  if (token.size() != 16 + n || token[0] != 0x04 || token[1] != 0x04) [[unlikely]] return false;
  for (uint32_t i = 3; i < 8; ++i)
    if (token[i] != 0xFF) [[unlikely]] return false;
  const uint8_t flags = token[2];
  if (((flags & kSentByAcceptor) != 0) != initiator_ || ((flags & kAcceptorSubkey) != 0) != acceptor_subkey_ || (flags & ~0x05u)) [[unlikely]] return false;
  ByteBuffer data(allocator);
  if (!data.append(message) || !data.append(token.first(16))) [[unlikely]] return false;
  return verify_checksum(allocator, key_, type, initiator_ ? kAcceptorSign : kInitiatorSign, data.view(), token.subview(16)) && check_sequence(get_be64(token.subview(8, 8)));
}

// --- rc4-hmac (RFC 4757 7.2 and 7.3) ---

bool GssKerberosSecurity::wrap_rc4(allocators::IAllocator& allocator, crypto::IRandom& random, ConstByteView message, bool confidential, ByteBuffer* out) {
  // TOK_ID 02 01, SGN_ALG 11 00 (HMAC-MD5), SEAL_ALG 10 00 (RC4) or FF FF, filler FF FF, SND_SEQ (8), SGN_CKSUM (8), confounder (8), data and
  // one byte of padding.
  uint8_t inner_header[8] = {0x02, 0x01, 0x11, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
  if (confidential) {
    inner_header[4] = 0x10;
    inner_header[5] = 0x00;
  }
  uint8_t seq_plain[8] = {uint8_t(send_ >> 24), uint8_t(send_ >> 16), uint8_t(send_ >> 8), uint8_t(send_)};
  const uint8_t direction = initiator_ ? 0x00 : 0xFF;
  for (uint32_t i = 4; i < 8; ++i) seq_plain[i] = direction;
  uint8_t confounder[8];
  if (!random.fill(ByteView(confounder))) [[unlikely]] return false;
  ByteBuffer body(allocator);   // SND_SEQ | SGN_CKSUM | confounder | data | pad, then framed
  if (!body.append(ConstByteView(inner_header)) || !body.put_zeros(16) || !body.append(ConstByteView(confounder)) || !body.append(message) || !body.put8(1)) [[unlikely]]
    return false;
  ByteView b = body.writable_view();
  uint8_t sum[8];
  rc4_checksum(key_, 13, ConstByteView(inner_header), ConstByteView(confounder), ConstByteView(b).subview(32), sum);
  (void)b.subview(16, 8).copy_from(ConstByteView(sum));
  if (confidential) {
    uint8_t klocal[16], kcrypt[16];
    for (uint32_t i = 0; i < 16; ++i) klocal[i] = key_.bytes[i] ^ 0xF0;
    rc4_derive(ConstByteView(klocal), ConstByteView(seq_plain).first(4), kcrypt);
    crypto::Rc4 rc4;
    const bool keyed = rc4.set_key(ConstByteView(kcrypt));
    secure_zero(ByteView(klocal));
    secure_zero(ByteView(kcrypt));
    if (!keyed) [[unlikely]] return false;
    rc4.apply(b.subview(24));   // the confounder and the data, one key stream
  }
  uint8_t kseq[16];
  rc4_derive(key_.view(), ConstByteView(sum), kseq);
  crypto::Rc4 seq_rc4;
  if (!seq_rc4.set_key(ConstByteView(kseq)) || !seq_rc4.apply(ConstByteView(seq_plain), b.subview(8, 8))) [[unlikely]] return false;
  secure_zero(ByteView(kseq));
  if (!gss_frame(ConstByteView(kOidKrb5), body.view(), out)) [[unlikely]] return false;
  secure_zero(body.writable_view());
  send_ = (send_ + 1) & 0xFFFFFFFFu;
  return true;
}

bool GssKerberosSecurity::unwrap_rc4(allocators::IAllocator& allocator, ConstByteView token, ByteBuffer* out, bool* confidential) {
  ConstByteView oid, inner;
  if (!gss_unframe(token, &oid, &inner) || !oid.equals(ConstByteView(kOidKrb5)) || inner.size() < 32 + 1) [[unlikely]] return false;
  if (inner[0] != 0x02 || inner[1] != 0x01 || inner[2] != 0x11 || inner[3] != 0x00 || inner[6] != 0xFF || inner[7] != 0xFF) [[unlikely]] return false;
  const bool sealed = inner[4] == 0x10 && inner[5] == 0x00;
  if (!sealed && !(inner[4] == 0xFF && inner[5] == 0xFF)) [[unlikely]] return false;
  ByteBuffer body(allocator);
  if (!body.append(inner)) [[unlikely]] return false;
  ByteView b = body.writable_view();
  const ConstByteView sum = ConstByteView(b).subview(16, 8);
  uint8_t kseq[16], seq_plain[8];
  rc4_derive(key_.view(), sum, kseq);
  crypto::Rc4 seq_rc4;
  if (!seq_rc4.set_key(ConstByteView(kseq)) || !seq_rc4.apply(ConstByteView(b).subview(8, 8), ByteView(seq_plain))) [[unlikely]] return false;
  secure_zero(ByteView(kseq));
  const uint8_t direction = initiator_ ? 0xFF : 0x00;   // the other end's
  for (uint32_t i = 4; i < 8; ++i)
    if (seq_plain[i] != direction) [[unlikely]] return false;
  if (sealed) {
    uint8_t klocal[16], kcrypt[16];
    for (uint32_t i = 0; i < 16; ++i) klocal[i] = key_.bytes[i] ^ 0xF0;
    rc4_derive(ConstByteView(klocal), ConstByteView(seq_plain).first(4), kcrypt);
    crypto::Rc4 rc4;
    const bool keyed = rc4.set_key(ConstByteView(kcrypt));
    secure_zero(ByteView(klocal));
    secure_zero(ByteView(kcrypt));
    if (!keyed) [[unlikely]] return false;
    rc4.apply(b.subview(24));
  }
  uint8_t expected[8];
  rc4_checksum(key_, 13, ConstByteView(b).first(8), ConstByteView(b).subview(24, 8), ConstByteView(b).subview(32), expected);
  const uint32_t sequence = (uint32_t(seq_plain[0]) << 24) | (uint32_t(seq_plain[1]) << 16) | (uint32_t(seq_plain[2]) << 8) | seq_plain[3];
  const ConstByteView data = ConstByteView(b).subview(32);
  const uint8_t pad = data[data.size() - 1];
  bool ok = crypto::equal_constant_time(expected, sum.data(), 8) && pad >= 1 && pad <= 8 && pad <= data.size();
  for (uint32_t i = 0; ok && i < pad; ++i) ok = data[data.size() - 1 - i] == pad;
  ok = ok && check_sequence(sequence) && out->append(data.first(data.size() - pad));
  secure_zero(body.writable_view());
  if (!ok) [[unlikely]] return false;
  if (confidential) *confidential = sealed;
  return true;
}

bool GssKerberosSecurity::mic_rc4(ConstByteView message, ByteBuffer* out) {
  // TOK_ID 01 01, SGN_ALG 11 00, filler FF FF FF FF, SND_SEQ, SGN_CKSUM (usage 15).
  uint8_t inner[24] = {0x01, 0x01, 0x11, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
  uint8_t sum[8];
  rc4_checksum(key_, 15, ConstByteView(inner).first(8), message, ConstByteView(), sum);
  uint8_t seq_plain[8] = {uint8_t(send_ >> 24), uint8_t(send_ >> 16), uint8_t(send_ >> 8), uint8_t(send_)};
  for (uint32_t i = 4; i < 8; ++i) seq_plain[i] = initiator_ ? 0x00 : 0xFF;
  uint8_t kseq[16];
  rc4_derive(key_.view(), ConstByteView(sum), kseq);
  crypto::Rc4 rc4;
  if (!rc4.set_key(ConstByteView(kseq)) || !rc4.apply(ConstByteView(seq_plain), ByteView(inner).subview(8, 8))) [[unlikely]] return false;
  secure_zero(ByteView(kseq));
  (void)ByteView(inner).subview(16, 8).copy_from(ConstByteView(sum));
  if (!gss_frame(ConstByteView(kOidKrb5), ConstByteView(inner), out)) [[unlikely]] return false;
  send_ = (send_ + 1) & 0xFFFFFFFFu;
  return true;
}

bool GssKerberosSecurity::verify_mic_rc4(ConstByteView message, ConstByteView token) {
  ConstByteView oid, inner;
  if (!gss_unframe(token, &oid, &inner) || !oid.equals(ConstByteView(kOidKrb5)) || inner.size() != 24) [[unlikely]] return false;
  const uint8_t want[8] = {0x01, 0x01, 0x11, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
  if (!inner.first(8).equals(ConstByteView(want))) [[unlikely]] return false;
  uint8_t expected[8], kseq[16], seq_plain[8];
  rc4_checksum(key_, 15, inner.first(8), message, ConstByteView(), expected);
  if (!crypto::equal_constant_time(expected, inner.subview(16, 8).data(), 8)) [[unlikely]] return false;
  rc4_derive(key_.view(), inner.subview(16, 8), kseq);
  crypto::Rc4 rc4;
  if (!rc4.set_key(ConstByteView(kseq)) || !rc4.apply(inner.subview(8, 8), ByteView(seq_plain))) [[unlikely]] return false;
  secure_zero(ByteView(kseq));
  for (uint32_t i = 4; i < 8; ++i)
    if (seq_plain[i] != (initiator_ ? 0xFF : 0x00)) [[unlikely]] return false;
  return check_sequence((uint32_t(seq_plain[0]) << 24) | (uint32_t(seq_plain[1]) << 16) | (uint32_t(seq_plain[2]) << 8) | seq_plain[3]);
}

// --- The initiator ---

bool GssKerberosInitiator::init(const Credential& ticket, uint64_t now, uint32_t flags, ByteBuffer* out, ConstByteView channel_binding) {
  started_ = complete_ = false;
  error_code_ = 0;
  session_key_ = ticket.session_key;
  uint8_t r[8] = {};
  if (!session_key_.valid() || !random_key(session_key_.etype, random_, &subkey_) || !random_.fill(ByteView(r))) [[unlikely]] return false;
  sequence_ = ((uint32_t(r[0]) << 24) | (uint32_t(r[1]) << 16) | (uint32_t(r[2]) << 8) | r[3]) & 0x7FFFFFFF;
  cusec_ = ((uint32_t(r[4]) << 16) | (uint32_t(r[5]) << 8) | r[6]) % 1000000;
  ctime_ = now;
  // RFC 4121 4.1.1: Lgth 16, Bnd (MD5 of the channel bindings; none: zero), Flags (little-endian). No delegation, so nothing after.
  flags &= ~gss_flag::kDelegation;
  uint8_t checksum[24] = {16, 0, 0, 0};
  if (channel_binding.size() == 16) ByteView(checksum).subview(4, 16).copy_from(channel_binding);
  checksum[20] = uint8_t(flags);
  checksum[21] = uint8_t(flags >> 8);
  checksum[22] = uint8_t(flags >> 16);
  checksum[23] = uint8_t(flags >> 24);
  PrincipalName cname;
  if (!split_principal(ticket.client_name_type, ticket.client_name.view(), &cname)) [[unlikely]] return false;
  AuthenticatorFields a;
  a.crealm = ticket.client_realm.view();
  a.cname = &cname;
  a.checksum_type = cksumtype::kGss;
  a.checksum = ConstByteView(checksum);
  a.cusec = cusec_;
  a.ctime = ctime_;
  a.subkey = &subkey_;
  a.has_seq = true;
  a.seq = sequence_;
  ByteBuffer authenticator(allocator_), sealed(allocator_), body(allocator_);
  bool ok = encode_authenticator(a, &authenticator) && encrypt(allocator_, session_key_, usage::kApReqAuthenticator, authenticator.view(), random_, &sealed);
  secure_zero(authenticator.writable_view());
  if (!ok) [[unlikely]] return false;
  EncryptedData ed;
  ed.etype = session_key_.etype;
  ed.cipher = sealed.view();
  const uint8_t tok_id[2] = {0x01, 0x00};
  ok = body.append(ConstByteView(tok_id)) && encode_ap_req((flags & gss_flag::kMutual) ? ap_option::kMutualRequired : 0, ticket.ticket.view(), ed, &body) &&
       gss_frame(ConstByteView(kOidKrb5), body.view(), out);
  started_ = ok;
  return ok;
}

GssStatus GssKerberosInitiator::step(ConstByteView token) {
  if (!started_ || complete_) [[unlikely]] return GssStatus::Failed;
  error_code_ = 0;
  ConstByteView message = token;
  ConstByteView oid, inner;
  if (gss_unframe(token, &oid, &inner)) {
    if ((!oid.equals(ConstByteView(kOidKrb5)) && !oid.equals(ConstByteView(kOidMsKrb5))) || inner.size() < 2) [[unlikely]] return GssStatus::Failed;
    const bool rep = inner[0] == 0x02 && inner[1] == 0x00, error = inner[0] == 0x03 && inner[1] == 0x00;
    if (!rep && !error) [[unlikely]] return GssStatus::Failed;
    message = inner.subview(2);
  }
  const int32_t type = message_type(message);
  if (type == msg::kError) {
    KrbError e;
    if (parse_krb_error(message, &e)) error_code_ = e.error_code;
    return GssStatus::Failed;
  }
  EncryptedData enc;
  if (type != msg::kApRep || !parse_ap_rep(message, &enc) || enc.etype != session_key_.etype) [[unlikely]] return GssStatus::Failed;
  ByteBuffer plain(allocator_);
  if (!decrypt(allocator_, session_key_, usage::kApRepPart, enc.cipher, &plain)) [[unlikely]] return GssStatus::Failed;
  EncApRepPart part;
  bool ok = parse_enc_ap_rep_part(plain.view(), &part) && part.ctime == ctime_ && part.cusec == cusec_;
  Key acceptor;
  if (ok && part.has_subkey) ok = acceptor.set(part.subkey_type, part.subkey_value);
  secure_zero(plain.writable_view());
  if (!ok) [[unlikely]] return GssStatus::Failed;
  security_.start(part.has_subkey ? acceptor : subkey_, true, part.has_subkey, sequence_, part.has_seq ? part.seq : 0);
  complete_ = true;
  return GssStatus::Complete;
}

// --- SPNEGO ---

bool encode_neg_token_init(ArrayView<const ConstByteView> mechanisms, ConstByteView mech_token, ByteBuffer* out, ByteBuffer* mech_list) {
  {
    DerWriter l(*mech_list);
    const uint64_t seq = l.begin(der::kSequence);
    for (const ConstByteView& oid : mechanisms) l.raw(oid);
    l.end(seq);
    if (!l.ok()) [[unlikely]] return false;
  }
  ByteBuffer inner(out->allocator());
  DerWriter w(inner);
  const uint64_t choice = w.begin_explicit(0);
  const uint64_t seq = w.begin(der::kSequence);
  w.explicit_raw(0, mech_list->view());
  if (!mech_token.empty()) w.explicit_octets(2, mech_token);
  w.end(seq);
  w.end(choice);
  return w.ok() && gss_frame(ConstByteView(kOidSpnego), inner.view(), out);
}

bool encode_neg_token_resp(int32_t state, ConstByteView supported_mech, ConstByteView response_token, ConstByteView mic, ByteBuffer* out) {
  DerWriter w(*out);
  const uint64_t choice = w.begin_explicit(1);
  const uint64_t seq = w.begin(der::kSequence);
  if (state >= 0) {
    const uint64_t m = w.begin_explicit(0);
    const uint8_t v = uint8_t(state);
    w.tlv(der::kEnumerated, ConstByteView(&v, 1));
    w.end(m);
  }
  if (!supported_mech.empty()) w.explicit_raw(1, supported_mech);
  if (!response_token.empty()) w.explicit_octets(2, response_token);
  if (!mic.empty()) w.explicit_octets(3, mic);
  w.end(seq);
  w.end(choice);
  return w.ok();
}

bool parse_neg_token_resp(ConstByteView token, NegTokenResp* out) {
  DerReader whole(token), choice, seq;
  if (!whole.enter(der::context(1), &choice) || !whole.at_end() || !choice.enter(der::kSequence, &seq) || !choice.at_end()) [[unlikely]] return false;
  *out = NegTokenResp();
  DerReader f;
  bool present;
  if (!seq.optional_explicit(0, &f, &present)) [[unlikely]] return false;
  if (present) {
    ConstByteView v;
    if (!f.expect(der::kEnumerated, &v) || !f.at_end() || v.size() != 1 || v[0] > 3) [[unlikely]] return false;
    out->has_state = true;
    out->state = v[0];
  }
  if (seq.peek() == der::context(1)) {
    if (!seq.explicit_raw(1, &out->supported_mech) || out->supported_mech.empty() || out->supported_mech[0] != der::kOid) [[unlikely]] return false;
  }
  if (seq.peek() == der::context(2) && !seq.explicit_octets(2, &out->response_token)) [[unlikely]] return false;
  if (seq.peek() == der::context(3) && !seq.explicit_octets(3, &out->mic)) [[unlikely]] return false;
  return seq.at_end() && seq.ok();
}

}  // namespace network::kerberos
