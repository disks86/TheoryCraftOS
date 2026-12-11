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

#include "Network/Vpn/Ipsec/Ikev1Message.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::ipsec::ikev1 {

namespace {
void put16(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v);
}
void put32(uint8_t* p, uint32_t v) {
  put16(p, v >> 16);
  put16(p + 2, v);
}
void put64(uint8_t* p, uint64_t v) {
  put32(p, static_cast<uint32_t>(v >> 32));
  put32(p + 4, static_cast<uint32_t>(v));
}
uint64_t get64(const uint8_t* p) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < 8; ++i) v = (v << 8) | p[i];
  return v;
}
bool append16(ByteBuffer* b, uint32_t v) {
  uint8_t x[2];
  put16(x, v);
  return b->append(ConstByteView(x));
}
bool append32(ByteBuffer* b, uint32_t v) {
  uint8_t x[4];
  put32(x, v);
  return b->append(ConstByteView(x));
}
// A basic (TV) attribute.
bool attribute(ByteBuffer* b, uint16_t type, uint16_t value) { return append16(b, 0x8000u | type) && append16(b, value); }
// A duration: TV when it fits in 16 bits, else TLV with 4 bytes.
bool duration(ByteBuffer* b, uint16_t type, uint32_t value) {
  if (value <= 0xFFFF) return attribute(b, type, static_cast<uint16_t>(value));
  return append16(b, type) && append16(b, 4) && append32(b, value);
}
}  // namespace

const uint8_t kVendorNatTRfc3947[16] = {0x4a, 0x13, 0x1c, 0x81, 0x07, 0x03, 0x58, 0x45, 0x5c, 0x57, 0x28, 0xf2, 0x0e, 0x95, 0x45, 0x2f};
const uint8_t kVendorNatTDraft02[16] = {0xcd, 0x60, 0x46, 0x43, 0x35, 0xdf, 0x21, 0xf8, 0x7c, 0xfd, 0xb2, 0xfc, 0x68, 0xb6, 0xa4, 0x48};
const uint8_t kVendorNatTDraft02n[16] = {0x90, 0xcb, 0x80, 0x91, 0x3e, 0xbb, 0x69, 0x6e, 0x08, 0x63, 0x81, 0xb5, 0xec, 0x42, 0x7b, 0x1f};
const uint8_t kVendorNatTDraft03[16] = {0x7d, 0x94, 0x19, 0xa6, 0x53, 0x10, 0xca, 0x6f, 0x2c, 0x17, 0x9d, 0x92, 0x15, 0x52, 0x9d, 0x56};
const uint8_t kVendorDpd[16] = {0xaf, 0xca, 0xd7, 0x13, 0x68, 0xa1, 0xf1, 0xc9, 0x6b, 0x86, 0x96, 0xfc, 0x77, 0x57, 0x01, 0x00};
const uint8_t kVendorFragmentation[16] = {0x40, 0x48, 0xb7, 0xd5, 0x6e, 0xbc, 0xe8, 0x85, 0x25, 0xe7, 0xde, 0x7f, 0x00, 0xd6, 0xc2, 0xd3};

const char* notify_name(uint16_t type) {
  switch (type) {
    case kNotifyInvalidPayloadType: return "INVALID-PAYLOAD-TYPE";
    case kNotifyNoProposalChosen: return "NO-PROPOSAL-CHOSEN";
    case kNotifyPayloadMalformed: return "PAYLOAD-MALFORMED";
    case kNotifyInvalidKeyInformation: return "INVALID-KEY-INFORMATION";
    case kNotifyInvalidIdInformation: return "INVALID-ID-INFORMATION";
    case kNotifyInvalidHashInformation: return "INVALID-HASH-INFORMATION";
    case kNotifyAuthenticationFailed: return "AUTHENTICATION-FAILED";
    case kNotifyInvalidSignature: return "INVALID-SIGNATURE";
    case kNotifyResponderLifetime: return "RESPONDER-LIFETIME";
    case kNotifyReplayStatus: return "REPLAY-STATUS";
    case kNotifyInitialContact: return "INITIAL-CONTACT";
    case kNotifyRUThere: return "R-U-THERE";
    case kNotifyRUThereAck: return "R-U-THERE-ACK";
    default: return type < 8192 ? "an error notification" : "a status notification";
  }
}

// ---- header and payloads

bool parse_header(ConstByteView message, Header* out) {
  ByteReader in(message);
  const ConstByteView ci = in.take(8), cr = in.take(8);
  out->next_payload = in.u8();
  out->version = in.u8();
  out->exchange = in.u8();
  out->flags = in.u8();
  out->message_id = in.be32();
  out->length = in.be32();
  if (!in.ok()) [[unlikely]] return false;
  out->cookie_i = get64(ci.data());
  out->cookie_r = get64(cr.data());
  if ((out->version >> 4) != 1 || out->length < kHeaderBytes || out->length > message.size()) [[unlikely]] return false;
  return true;
}

void write_header(const Header& h, uint8_t* out) {
  put64(out, h.cookie_i);
  put64(out + 8, h.cookie_r);
  out[16] = h.next_payload;
  out[17] = h.version;
  out[18] = h.exchange;
  out[19] = h.flags;
  put32(out + 20, h.message_id);
  put32(out + 24, h.length);
}

const Payload* Payloads::find(uint8_t type, uint32_t nth) const {
  for (uint32_t i = 0; i < count; ++i)
    if (items[i].type == type && nth-- == 0) return &items[i];
  return nullptr;
}

uint32_t Payloads::count_of(uint8_t type) const {
  uint32_t n = 0;
  for (uint32_t i = 0; i < count; ++i) n += items[i].type == type;
  return n;
}

bool parse_chain(uint8_t first, ConstByteView data, Payloads* out) {
  out->count = 0;
  ByteReader in(data);
  uint8_t type = first;
  while (type != kPayloadNone) {
    const uint64_t at = in.position();
    const uint8_t next = in.u8();
    const uint8_t reserved = in.u8();
    const uint16_t length = in.be16();
    if (!in.ok() || length < 4 || reserved != 0) [[unlikely]] return false;
    const ConstByteView body = in.take(length - 4u);
    if (!in.ok() || out->count >= Payloads::kMax) [[unlikely]] return false;
    Payload& p = out->items[out->count++];
    p.type = type;
    p.body = body;
    p.whole = data.subview(at, length);
    type = next;
  }
  return true;
}

bool ChainBuilder::add2(uint8_t type, ConstByteView a, ConstByteView b) {
  const uint64_t length = 4 + a.size() + b.size();
  if (length > 0xFFFF) [[unlikely]] return false;
  const uint64_t at = out_.size();
  uint8_t header[4] = {kPayloadNone, 0, 0, 0};
  put16(header + 2, static_cast<uint32_t>(length));
  if (!out_.append(ConstByteView(header)) || !out_.append(a) || !out_.append(b)) [[unlikely]] return false;
  if (last_ >= 0) (void)out_.patch8(static_cast<uint64_t>(last_), type);
  else first_ = type;
  last_ = static_cast<int64_t>(at);
  return true;
}

// ---- SA payloads

namespace {

Prf prf_from_hash(uint16_t hash) {
  switch (hash) {
    case kHashSha1: return Prf::HmacSha1;
    case kHashSha256: return Prf::HmacSha256;
    case kHashSha384: return Prf::HmacSha384;
    case kHashSha512: return Prf::HmacSha512;
    default: return Prf::None;
  }
}
uint16_t hash_of(Integrity i) {
  switch (i) {
    case Integrity::HmacSha1_96: return kHashSha1;
    case Integrity::HmacSha256_128: return kHashSha256;
    case Integrity::HmacSha384_192: return kHashSha384;
    case Integrity::HmacSha512_256: return kHashSha512;
    default: return 0;
  }
}
Prf prf_of(Integrity i) { return prf_from_hash(hash_of(i)); }
Integrity integrity_from_auth(uint16_t a) {
  switch (a) {
    case kAuthHmacSha1: return Integrity::HmacSha1_96;
    case kAuthHmacSha256: return Integrity::HmacSha256_128;
    case kAuthHmacSha384: return Integrity::HmacSha384_192;
    case kAuthHmacSha512: return Integrity::HmacSha512_256;
    default: return Integrity::None;
  }
}
uint16_t auth_of(Integrity i) {
  switch (i) {
    case Integrity::HmacSha1_96: return kAuthHmacSha1;
    case Integrity::HmacSha256_128: return kAuthHmacSha256;
    case Integrity::HmacSha384_192: return kAuthHmacSha384;
    case Integrity::HmacSha512_256: return kAuthHmacSha512;
    default: return 0;
  }
}
// The ESP transform ID of a cipher IKEv1 can offer (0: none; ChaCha20-Poly1305 has no IKEv1 transform).
uint8_t esp_transform_id(Encryption e) {
  switch (e) {
    case Encryption::AesCbc: return kTransformEspAes;
    case Encryption::TripleDesCbc: return kTransformEsp3Des;
    case Encryption::AesGcm16: return kTransformEspAesGcm16;
    case Encryption::AesGcm12: return kTransformEspAesGcm12;
    case Encryption::AesGcm8: return kTransformEspAesGcm8;
    case Encryption::ChaCha20Poly1305:
    case Encryption::None: return 0;
  }
  return 0;
}
// (RFC 2409 6 and the IANA "IPSEC Attributes" group descriptions: every known group but Curve25519 and Curve448, which are not defined for IKEv1.)
bool group_v1(DhGroup g) { return dh_group_known(g) && g != DhGroup::Curve25519 && g != DhGroup::Curve448; }

bool parse_transform(ConstByteView body, bool phase1, Transform* t) {
  ByteReader in(body);
  t->number = in.u8();
  t->id = in.u8();
  (void)in.be16();
  if (!in.ok()) [[unlikely]] return false;
  uint16_t encryption = 0, life_type = 0;
  if (!phase1) {
    if (t->id == kTransformEsp3Des) {
      t->encryption = Encryption::TripleDesCbc;
      t->key_bits = 192;
    } else if (t->id == kTransformEspAes) {
      t->encryption = Encryption::AesCbc;
    } else if (t->id == kTransformEspAesGcm16) {
      t->encryption = Encryption::AesGcm16;
    } else if (t->id == kTransformEspAesGcm12) {
      t->encryption = Encryption::AesGcm12;
    } else if (t->id == kTransformEspAesGcm8) {
      t->encryption = Encryption::AesGcm8;
    } else {
      t->unknown = true;
    }
  } else if (t->id != kTransformKeyIke) {
    t->unknown = true;
  }
  while (!in.at_end()) {
    const uint16_t head = in.be16();
    const uint16_t type = head & 0x7FFF;
    uint64_t value = 0;
    if (head & 0x8000) {
      value = in.be16();
    } else {
      const uint16_t length = in.be16();
      const ConstByteView v = in.take(length);
      if (!in.ok()) [[unlikely]] return false;
      // (Only durations are variable here; anything wider than 32 bits is capped.)
      for (uint8_t b : v) value = value > 0xFFFFFFFFull ? value : (value << 8) | b;
      if (value > 0xFFFFFFFFull) value = 0xFFFFFFFFull;
    }
    if (!in.ok()) [[unlikely]] return false;
    if (phase1) {
      switch (type) {
        case kAttrEncryption: encryption = static_cast<uint16_t>(value); break;
        case kAttrHash:
          t->prf = prf_from_hash(static_cast<uint16_t>(value));
          t->unknown |= t->prf == Prf::None;
          break;
        case kAttrAuthMethod: t->auth_method = static_cast<uint16_t>(value); break;
        case kAttrGroup:
          t->group = static_cast<DhGroup>(value);
          t->unknown |= !group_v1(t->group);
          break;
        case kAttrLifeType: life_type = static_cast<uint16_t>(value); break;
        case kAttrLifeDuration:
          if (life_type == kLifeSeconds) t->life_seconds = static_cast<uint32_t>(value);
          else if (life_type == kLifeKilobytes) t->life_kilobytes = static_cast<uint32_t>(value);
          else t->unknown = true;
          break;
        case kAttrKeyLength: t->key_bits = static_cast<uint16_t>(value); break;
        default: t->unknown = true; break;
      }
    } else {
      switch (type) {
        case kAttrSaLifeType: life_type = static_cast<uint16_t>(value); break;
        case kAttrSaLifeDuration:
          if (life_type == kLifeSeconds) t->life_seconds = static_cast<uint32_t>(value);
          else if (life_type == kLifeKilobytes) t->life_kilobytes = static_cast<uint32_t>(value);
          else t->unknown = true;
          break;
        case kAttrGroupDescription:
          t->group = static_cast<DhGroup>(value);
          t->unknown |= !group_v1(t->group);
          break;
        case kAttrEncapsulation: t->encapsulation = static_cast<uint16_t>(value); break;
        case kAttrAuthAlgorithm:
          t->integrity = integrity_from_auth(static_cast<uint16_t>(value));
          t->unknown |= t->integrity == Integrity::None;
          break;
        case kAttrEspKeyLength: t->key_bits = static_cast<uint16_t>(value); break;
        default: t->unknown = true; break;
      }
    }
  }
  if (phase1) {
    if (encryption == kEncr3Des) {
      t->encryption = Encryption::TripleDesCbc;
      t->unknown |= t->key_bits != 0 && t->key_bits != 192;
      t->key_bits = 192;
    } else if (encryption == kEncrAes) {
      t->encryption = Encryption::AesCbc;
    } else {
      t->unknown = true;
    }
    t->unknown |= t->prf == Prf::None || t->group == DhGroup::None || t->auth_method == 0;
  } else if (is_aead(t->encryption)) {
    // (RFC 4106 8.1 / RFC 4303 3.2.3: AES-GCM is its own integrity, so its transform has no Authentication Algorithm attribute.)
    t->unknown |= t->integrity != Integrity::None;
  } else {
    t->unknown |= t->integrity == Integrity::None;
  }
  // (RFC 3602 5.4 and RFC 4106 8.1: the Key Length attribute is required for AES and is 128, 192 or 256.)
  if (t->encryption == Encryption::AesCbc || is_aes_gcm(t->encryption)) t->unknown |= t->key_bits != 128 && t->key_bits != 192 && t->key_bits != 256;
  return true;
}

}  // namespace

bool parse_sa(ConstByteView body, bool phase1, SaIn* out) {
  out->count = 0;
  ByteReader in(body);
  out->doi = in.be32();
  out->situation = in.be32();
  if (!in.ok() || out->doi != kDoiIpsec || out->situation != kSituationIdentityOnly) [[unlikely]] return false;
  uint8_t type = kPayloadProposal;
  while (type != kPayloadNone) {
    if (type != kPayloadProposal || out->count >= SaIn::kMax) [[unlikely]] return false;
    const uint8_t next = in.u8();
    (void)in.u8();
    const uint16_t length = in.be16();
    if (!in.ok() || length < 8) [[unlikely]] return false;
    ByteReader p(in.take(length - 4u));
    if (!in.ok()) [[unlikely]] return false;
    ProposalIn& proposal = out->items[out->count++];
    proposal.count = 0;
    proposal.number = p.u8();
    proposal.protocol = p.u8();
    proposal.spi_bytes = p.u8();
    const uint8_t transforms = p.u8();
    if (!p.ok() || proposal.spi_bytes > sizeof proposal.spi || !p.read_into(ByteView(proposal.spi).first(proposal.spi_bytes))) [[unlikely]] return false;
    uint8_t ttype = transforms ? kPayloadTransform : kPayloadNone;
    for (uint32_t i = 0; i < transforms; ++i) {
      const uint8_t tnext = p.u8();
      (void)p.u8();
      const uint16_t tlength = p.be16();
      if (!p.ok() || tlength < 8 || ttype != kPayloadTransform) [[unlikely]] return false;
      const ConstByteView tbody = p.take(tlength - 4u);
      if (!p.ok()) [[unlikely]] return false;
      if (proposal.count < ProposalIn::kMaxTransforms) {
        Transform& t = proposal.transforms[proposal.count];
        t = Transform();
        if (!parse_transform(tbody, phase1, &t)) [[unlikely]] return false;
        ++proposal.count;
      }
      ttype = tnext;
    }
    if (ttype != kPayloadNone || !p.at_end()) [[unlikely]] return false;
    type = next;
  }
  return out->count > 0 && in.at_end();
}

bool build_phase1_sa(const ProposalList& proposals, uint16_t auth_method, uint32_t life_seconds, ByteBuffer* out, const Transform* chosen,
                     uint8_t proposal_number) {
  out->clear();
  if (!append32(out, kDoiIpsec) || !append32(out, kSituationIdentityOnly)) [[unlikely]] return false;
  const uint64_t proposal_at = out->size();
  const uint8_t proposal_head[8] = {kPayloadNone, 0, 0, 0, proposal_number, kProtocolIsakmp, 0, 0};
  if (!out->append(ConstByteView(proposal_head))) [[unlikely]] return false;
  uint32_t number = 0;
  int64_t last = -1;
  if (chosen) {
    const Transform& t = *chosen;
    if ((t.encryption != Encryption::AesCbc && t.encryption != Encryption::TripleDesCbc) || !group_v1(t.group)) [[unlikely]] return false;
    uint16_t hash = 0;
    constexpr uint16_t kHashes[] = {kHashSha1, kHashSha256, kHashSha384, kHashSha512};
    for (const uint16_t h : kHashes)
      if (prf_from_hash(h) == t.prf) hash = h;
    if (!hash) [[unlikely]] return false;
    const uint8_t head[8] = {kPayloadNone, 0, 0, 0, t.number, kTransformKeyIke, 0, 0};
    bool ok = out->append(ConstByteView(head)) && attribute(out, kAttrEncryption, t.encryption == Encryption::AesCbc ? kEncrAes : kEncr3Des);
    if (t.encryption == Encryption::AesCbc) ok = ok && attribute(out, kAttrKeyLength, t.key_bits);
    ok = ok && attribute(out, kAttrHash, hash) && attribute(out, kAttrAuthMethod, t.auth_method) && attribute(out, kAttrGroup, static_cast<uint16_t>(t.group));
    if (t.life_seconds) ok = ok && attribute(out, kAttrLifeType, kLifeSeconds) && duration(out, kAttrLifeDuration, t.life_seconds);
    if (t.life_kilobytes) ok = ok && attribute(out, kAttrLifeType, kLifeKilobytes) && duration(out, kAttrLifeDuration, t.life_kilobytes);
    if (!ok || out->size() - proposal_at > 0xFFFF) [[unlikely]] return false;
    uint8_t length[2];
    put16(length, static_cast<uint32_t>(out->size() - proposal_at - 8));
    (void)out->patch8(proposal_at + 8 + 2, length[0]);
    (void)out->patch8(proposal_at + 8 + 3, length[1]);
    number = 1;
  }
  for (uint32_t pi = 0; pi < proposals.count && !chosen; ++pi) {
    const Proposal& p = proposals.items[pi];
    for (uint32_t c = 0; c < p.cipher_count; ++c) {
      const Proposal::Cipher& cipher = p.ciphers[c];
      if (cipher.encryption != Encryption::AesCbc && cipher.encryption != Encryption::TripleDesCbc) continue;
      for (uint32_t i = 0; i < p.integrity_count; ++i) {
        const uint16_t hash = hash_of(p.integrities[i]);
        if (!hash) continue;
        for (uint32_t g = 0; g < p.group_count; ++g) {
          if (!group_v1(p.groups[g])) continue;
          if (number >= 64) [[unlikely]] return false;
          const uint64_t at = out->size();
          const uint8_t head[8] = {kPayloadNone, 0, 0, 0, static_cast<uint8_t>(++number), kTransformKeyIke, 0, 0};
          bool ok = out->append(ConstByteView(head));
          ok = ok && attribute(out, kAttrEncryption, cipher.encryption == Encryption::AesCbc ? kEncrAes : kEncr3Des);
          if (cipher.encryption == Encryption::AesCbc) ok = ok && attribute(out, kAttrKeyLength, cipher.key_bits);
          ok = ok && attribute(out, kAttrHash, hash) && attribute(out, kAttrAuthMethod, auth_method) &&
               attribute(out, kAttrGroup, static_cast<uint16_t>(p.groups[g]));
          if (life_seconds) ok = ok && attribute(out, kAttrLifeType, kLifeSeconds) && duration(out, kAttrLifeDuration, life_seconds);
          if (!ok || out->size() - at > 0xFFFF) [[unlikely]] return false;
          uint8_t length[2];
          put16(length, static_cast<uint32_t>(out->size() - at));
          (void)out->patch8(at + 2, length[0]);
          (void)out->patch8(at + 3, length[1]);
          if (last >= 0) (void)out->patch8(static_cast<uint64_t>(last), kPayloadTransform);
          last = static_cast<int64_t>(at);
        }
      }
    }
  }
  if (number == 0 || out->size() - proposal_at > 0xFFFF) [[unlikely]] return false;
  uint8_t length[2];
  put16(length, static_cast<uint32_t>(out->size() - proposal_at));
  return out->patch8(proposal_at + 2, length[0]) && out->patch8(proposal_at + 3, length[1]) && out->patch8(proposal_at + 7, static_cast<uint8_t>(number));
}

bool build_phase2_sa(const ProposalList& proposals, uint32_t spi, uint16_t encapsulation, DhGroup group, uint32_t life_seconds, ByteBuffer* out,
                     const Transform* chosen, uint8_t proposal_number) {
  out->clear();
  if (!append32(out, kDoiIpsec) || !append32(out, kSituationIdentityOnly)) [[unlikely]] return false;
  const uint64_t proposal_at = out->size();
  uint8_t proposal_head[12] = {kPayloadNone, 0, 0, 0, proposal_number, kProtocolEsp, 4, 0};
  put32(proposal_head + 8, spi);
  if (!out->append(ConstByteView(proposal_head))) [[unlikely]] return false;
  uint32_t number = 0;
  int64_t last = -1;
  auto add = [&](Encryption e, uint16_t key_bits, Integrity integ, uint8_t transform_number) {
    const uint64_t at = out->size();
    const uint8_t id = esp_transform_id(e);
    if (id == 0) [[unlikely]] return false;
    const uint8_t head[8] = {kPayloadNone, 0, 0, 0, transform_number, id, 0, 0};
    bool ok = out->append(ConstByteView(head));
    if (life_seconds) ok = ok && attribute(out, kAttrSaLifeType, kLifeSeconds) && duration(out, kAttrSaLifeDuration, life_seconds);
    if (group != DhGroup::None) ok = ok && attribute(out, kAttrGroupDescription, static_cast<uint16_t>(group));
    ok = ok && attribute(out, kAttrEncapsulation, encapsulation);
    if (!is_aead(e)) ok = ok && attribute(out, kAttrAuthAlgorithm, auth_of(integ));
    if (e == Encryption::AesCbc || is_aes_gcm(e)) ok = ok && attribute(out, kAttrEspKeyLength, key_bits);
    if (!ok || out->size() - at > 0xFFFF) [[unlikely]] return false;
    uint8_t length[2];
    put16(length, static_cast<uint32_t>(out->size() - at));
    (void)out->patch8(at + 2, length[0]);
    (void)out->patch8(at + 3, length[1]);
    if (last >= 0) (void)out->patch8(static_cast<uint64_t>(last), kPayloadTransform);
    last = static_cast<int64_t>(at);
    ++number;
    return true;
  };
  if (chosen) {
    if (!add(chosen->encryption, chosen->key_bits, chosen->integrity, chosen->number)) [[unlikely]] return false;
  } else {
    for (uint32_t pi = 0; pi < proposals.count; ++pi) {
      const Proposal& p = proposals.items[pi];
      for (uint32_t c = 0; c < p.cipher_count; ++c) {
        const Proposal::Cipher& cipher = p.ciphers[c];
        if (esp_transform_id(cipher.encryption) == 0) continue;
        if (is_aead(cipher.encryption)) {
          if (number >= 64) [[unlikely]] return false;
          if (!add(cipher.encryption, cipher.key_bits, Integrity::None, static_cast<uint8_t>(number + 1))) [[unlikely]] return false;
          continue;
        }
        for (uint32_t i = 0; i < p.integrity_count; ++i) {
          if (!auth_of(p.integrities[i])) continue;
          if (number >= 64) [[unlikely]] return false;
          if (!add(cipher.encryption, cipher.key_bits, p.integrities[i], static_cast<uint8_t>(number + 1))) [[unlikely]] return false;
        }
      }
    }
  }
  if (number == 0 || out->size() - proposal_at > 0xFFFF) [[unlikely]] return false;
  uint8_t length[2];
  put16(length, static_cast<uint32_t>(out->size() - proposal_at));
  return out->patch8(proposal_at + 2, length[0]) && out->patch8(proposal_at + 3, length[1]) && out->patch8(proposal_at + 7, static_cast<uint8_t>(number));
}

bool phase1_acceptable(const ProposalList& offered, uint16_t auth_method, const Transform& t) {
  if (t.unknown || t.auth_method != auth_method) return false;
  for (uint32_t pi = 0; pi < offered.count; ++pi) {
    const Proposal& p = offered.items[pi];
    bool cipher = false, hash = false, group = false;
    for (uint32_t c = 0; c < p.cipher_count; ++c) cipher |= p.ciphers[c].encryption == t.encryption && p.ciphers[c].key_bits == t.key_bits;
    for (uint32_t i = 0; i < p.integrity_count; ++i) hash |= prf_of(p.integrities[i]) == t.prf;
    for (uint32_t g = 0; g < p.group_count; ++g) group |= p.groups[g] == t.group;
    if (cipher && hash && group) return true;
  }
  return false;
}

bool phase2_acceptable(const ProposalList& offered, const Transform& t) {
  if (t.unknown) return false;
  for (uint32_t pi = 0; pi < offered.count; ++pi) {
    const Proposal& p = offered.items[pi];
    bool cipher = false, integrity = false;
    for (uint32_t c = 0; c < p.cipher_count; ++c) cipher |= p.ciphers[c].encryption == t.encryption && p.ciphers[c].key_bits == t.key_bits;
    for (uint32_t i = 0; i < p.integrity_count; ++i) integrity |= p.integrities[i] == t.integrity;
    integrity |= is_aead(t.encryption) && t.integrity == Integrity::None;
    if (cipher && integrity) return true;
  }
  return false;
}

// ---- keys

void Phase1Keys::wipe() {
  wipe_bytes(ByteView(skeyid));
  wipe_bytes(ByteView(skeyid_d));
  wipe_bytes(ByteView(skeyid_a));
  wipe_bytes(ByteView(skeyid_e));
  wipe_bytes(ByteView(last_block));
  cipher.wipe();
}

void hash_parts(const Phase1Keys& keys, ConstByteView key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView d, uint8_t* out) {
  prf_parts(keys.prf, key, a, b, c, d, out);
}

bool derive_phase1(const Suite& suite, ConstByteView psk, ConstByteView ni, ConstByteView nr, ConstByteView shared, ConstByteView gxi, ConstByteView gxr,
                   uint64_t cookie_i, uint64_t cookie_r, Phase1Keys* keys, uint8_t* iv) {
  keys->prf = suite.prf;
  keys->prf_bytes = prf_bytes(suite.prf);
  const uint32_t n = keys->prf_bytes;
  if (n == 0 || ni.size() > 256 || nr.size() > 256) [[unlikely]] return false;
  if (!psk.empty()) {
    prf_parts(suite.prf, psk, ni, nr, {}, {}, keys->skeyid);
  } else {
    uint8_t nonces[512];
    ByteView(nonces).first(ni.size()).copy_from(ni);
    ByteView(nonces).subview(ni.size(), nr.size()).copy_from(nr);
    prf_parts(suite.prf, ConstByteView(nonces, ni.size() + nr.size()), shared, {}, {}, {}, keys->skeyid);
  }
  uint8_t cookies[16];
  put64(cookies, cookie_i);
  put64(cookies + 8, cookie_r);
  const uint8_t zero = 0, one = 1, two = 2;
  const ConstByteView skeyid(keys->skeyid, n);
  prf_parts(suite.prf, skeyid, shared, ConstByteView(cookies), ConstByteView(&zero, 1), {}, keys->skeyid_d);
  prf_parts(suite.prf, skeyid, ConstByteView(keys->skeyid_d, n), shared, ConstByteView(cookies), ConstByteView(&one, 1), keys->skeyid_a);
  prf_parts(suite.prf, skeyid, ConstByteView(keys->skeyid_a, n), shared, ConstByteView(cookies), ConstByteView(&two, 1), keys->skeyid_e);
  // The cipher key: SKEYID_e's first bytes, or (when it is too short) K1 | K2 | ... with K1 = prf(SKEYID_e, 0), Kn = prf(SKEYID_e, Kn-1)
  // (RFC 2409 appendix B).
  const uint32_t key_bytes = encryption_key_bytes(suite.encryption, suite.key_bits);
  uint8_t key[64 + 64];
  if (key_bytes > sizeof key - 64) [[unlikely]] return false;
  if (key_bytes <= n) {
    ByteView(key).first(key_bytes).copy_from(ConstByteView(keys->skeyid_e, key_bytes));
  } else {
    uint32_t have = 0;
    prf(suite.prf, ConstByteView(keys->skeyid_e, n), ConstByteView(&zero, 1), key);
    have = n;
    while (have < key_bytes) {
      prf(suite.prf, ConstByteView(keys->skeyid_e, n), ConstByteView(key + have - n, n), key + have);
      have += n;
    }
  }
  const bool keyed = keys->cipher.set_key(suite.encryption, suite.key_bits, ConstByteView(key, key_bytes));
  wipe_bytes(ByteView(key));
  if (!keyed) [[unlikely]] return false;
  keys->block = keys->cipher.block_bytes();
  crypto::Hasher h(prf_hash(suite.prf));
  h.update(gxi);
  h.update(gxr);
  uint8_t digest[crypto::kMaxHashSize];
  h.finish(digest);
  ByteView(iv, keys->block).copy_from(ConstByteView(digest, keys->block));
  return true;
}

void phase2_iv(const Phase1Keys& keys, uint32_t message_id, uint8_t* iv) {
  uint8_t mid[4];
  put32(mid, message_id);
  crypto::Hasher h(prf_hash(keys.prf));
  h.update(ConstByteView(keys.last_block, keys.block));
  h.update(ConstByteView(mid));
  uint8_t digest[crypto::kMaxHashSize];
  h.finish(digest);
  ByteView(iv, keys.block).copy_from(ConstByteView(digest, keys.block));
}

bool derive_keymat(const Phase1Keys& keys, ConstByteView shared, uint8_t protocol, uint32_t spi, ConstByteView ni, ConstByteView nr, ByteView out) {
  uint8_t tail[5 + 256 + 256];
  if (ni.size() > 256 || nr.size() > 256 || out.size() > 8 * 64) [[unlikely]] return false;
  tail[0] = protocol;
  put32(tail + 1, spi);
  ByteView(tail).subview(5, ni.size()).copy_from(ni);
  ByteView(tail).subview(5 + ni.size(), nr.size()).copy_from(nr);
  const ConstByteView rest(tail, 5 + ni.size() + nr.size());
  const ConstByteView key(keys.skeyid_d, keys.prf_bytes);
  uint8_t block[crypto::kMaxHashSize];
  uint64_t done = 0;
  bool first = true;
  while (done < out.size()) {
    if (first) prf_parts(keys.prf, key, shared, rest, {}, {}, block);
    else prf_parts(keys.prf, key, ConstByteView(block, keys.prf_bytes), shared, rest, {}, block);
    first = false;
    const uint64_t take = out.size() - done < keys.prf_bytes ? out.size() - done : keys.prf_bytes;
    out.subview(done, take).copy_from(ConstByteView(block, take));
    done += take;
  }
  wipe_bytes(ByteView(block));
  return true;
}

// ---- encryption

bool seal(const Header& header, uint8_t first, ConstByteView inner, const Phase1Keys* keys, uint8_t* iv, ByteBuffer* out) {
  Header h = header;
  h.next_payload = first;
  uint64_t body = inner.size();
  if (keys) {
    h.flags |= kFlagEncryption;
    body = (inner.size() + keys->block - 1) / keys->block * keys->block;
    if (body == 0) body = keys->block;
  } else {
    h.flags &= static_cast<uint8_t>(~kFlagEncryption);
  }
  if (body > 0xFFFF0) [[unlikely]] return false;
  h.length = static_cast<uint32_t>(kHeaderBytes + body);
  uint8_t head[kHeaderBytes];
  write_header(h, head);
  const uint64_t at = out->size();
  if (!out->append(ConstByteView(head)) || !out->append(inner) || !out->put_zeros(body - inner.size())) [[unlikely]] return false;
  if (keys) {
    ByteView data = out->writable_view().subview(at + kHeaderBytes, body);
    keys->cipher.cbc(iv, data, false);
    ByteView(iv, keys->block).copy_from(data.subview(body - keys->block, keys->block));
  }
  return true;
}

bool open(ConstByteView message, const Phase1Keys& keys, uint8_t* iv, ByteBuffer* plain) {
  Header h;
  if (!parse_header(message, &h) || !(h.flags & kFlagEncryption) || keys.block == 0) [[unlikely]] return false;
  const uint64_t body = h.length - kHeaderBytes;
  if (body == 0 || body % keys.block) [[unlikely]] return false;
  plain->clear();
  if (!plain->append(message.subview(kHeaderBytes, body))) [[unlikely]] return false;
  uint8_t next_iv[16];
  ByteView(next_iv).first(keys.block).copy_from(message.subview(kHeaderBytes + body - keys.block, keys.block));
  keys.cipher.cbc(iv, plain->writable_view(), true);
  ByteView(iv, keys.block).copy_from(ConstByteView(next_iv, keys.block));
  return true;
}

// ---- fragmentation

bool fragment(ConstByteView message, uint16_t fragment_id, uint32_t limit, ByteBuffer* out, uint32_t* lengths, uint32_t* count) {
  Header h;
  if (!parse_header(message, &h) || limit <= kHeaderBytes + 8 + 16) [[unlikely]] return false;
  const uint32_t room = limit - kHeaderBytes - 8;
  const uint64_t pieces = (message.size() + room - 1) / room;
  if (pieces == 0 || pieces > kMaxFragments) [[unlikely]] return false;
  *count = 0;
  for (uint64_t i = 0; i < pieces; ++i) {
    const uint64_t at = i * room;
    const uint64_t n = message.size() - at < room ? message.size() - at : room;
    Header f = h;
    f.next_payload = kPayloadFragment;
    f.flags &= static_cast<uint8_t>(~kFlagEncryption);
    f.length = static_cast<uint32_t>(kHeaderBytes + 8 + n);
    uint8_t head[kHeaderBytes + 8];
    write_header(f, head);
    head[28] = kPayloadNone;
    head[29] = 0;
    put16(head + 30, static_cast<uint32_t>(8 + n));
    put16(head + 32, fragment_id);
    head[34] = static_cast<uint8_t>(i + 1);
    head[35] = i + 1 == pieces ? 1 : 0;
    if (!out->append(ConstByteView(head)) || !out->append(message.subview(at, n))) [[unlikely]] return false;
    lengths[(*count)++] = f.length;
  }
  return true;
}

void FragmentAssembly::reset() {
  store_.clear();
  active_ = false;
  have_ = 0;
  last_ = 0;
}

int FragmentAssembly::add(ConstByteView datagram, ByteBuffer* joined) {
  Header h;
  if (!parse_header(datagram, &h) || h.next_payload != kPayloadFragment) return -1;
  ByteReader in(datagram.subview(kHeaderBytes, h.length - kHeaderBytes));
  (void)in.u8();
  (void)in.u8();
  const uint16_t length = in.be16();
  const uint16_t id = in.be16();
  const uint8_t number = in.u8(), flags = in.u8();
  if (!in.ok() || length < 8 || length - 8u > in.remaining() || number == 0 || number > kMaxFragments) return -1;
  const ConstByteView data = in.take(length - 8u);
  if (!active_ || id != id_ || h.cookie_i != cookie_i_) {
    reset();
    active_ = true;
    id_ = id;
    cookie_i_ = h.cookie_i;
  }
  const uint32_t bit = 1u << (number - 1);
  if (have_ & bit) return 0;
  if (data.size() > kMaxBytes - store_.size()) [[unlikely]] {
    reset();
    return -1;
  }
  offsets_[number - 1] = static_cast<uint32_t>(store_.size());
  lengths_[number - 1] = static_cast<uint32_t>(data.size());
  if (!store_.append(data)) [[unlikely]] {
    reset();
    return -1;
  }
  have_ |= bit;
  if (flags & 1) last_ = number;
  if (!last_ || have_ != (last_ >= 32 ? ~0u : (1u << last_) - 1)) return 0;
  joined->clear();
  for (uint32_t i = 0; i < last_; ++i)
    if (!joined->append(store_.view().subview(offsets_[i], lengths_[i]))) [[unlikely]] {
      reset();
      return -1;
    }
  reset();
  return 1;
}

}  // namespace network::vpn::ipsec::ikev1
