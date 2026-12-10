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

#include "Network/Vpn/Ipsec/Ikev2Message.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::ipsec::ikev2 {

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
bool append16(ByteBuffer* b, uint32_t v) {
  uint8_t x[2];
  put16(x, v);
  return b->append(ConstByteView(x));
}

bool known_payload(uint8_t t) { return (t >= kPayloadSa && t <= kPayloadEap) || t == kPayloadSkf; }
}  // namespace

const char* notify_name(uint16_t type) {
  switch (type) {
    case kNotifyUnsupportedCriticalPayload: return "UNSUPPORTED_CRITICAL_PAYLOAD";
    case kNotifyInvalidIkeSpi: return "INVALID_IKE_SPI";
    case kNotifyInvalidMajorVersion: return "INVALID_MAJOR_VERSION";
    case kNotifyInvalidSyntax: return "INVALID_SYNTAX";
    case kNotifyInvalidMessageId: return "INVALID_MESSAGE_ID";
    case kNotifyInvalidSpi: return "INVALID_SPI";
    case kNotifyNoProposalChosen: return "NO_PROPOSAL_CHOSEN";
    case kNotifyInvalidKePayload: return "INVALID_KE_PAYLOAD";
    case kNotifyAuthenticationFailed: return "AUTHENTICATION_FAILED";
    case kNotifySinglePairRequired: return "SINGLE_PAIR_REQUIRED";
    case kNotifyNoAdditionalSas: return "NO_ADDITIONAL_SAS";
    case kNotifyInternalAddressFailure: return "INTERNAL_ADDRESS_FAILURE";
    case kNotifyFailedCpRequired: return "FAILED_CP_REQUIRED";
    case kNotifyTsUnacceptable: return "TS_UNACCEPTABLE";
    case kNotifyInvalidSelectors: return "INVALID_SELECTORS";
    case kNotifyTemporaryFailure: return "TEMPORARY_FAILURE";
    case kNotifyChildSaNotFound: return "CHILD_SA_NOT_FOUND";
    case kNotifyUnacceptableAddresses: return "UNACCEPTABLE_ADDRESSES";
    case kNotifyUnexpectedNatDetected: return "UNEXPECTED_NAT_DETECTED";
    case kNotifyRedirect: return "REDIRECT";
    case kNotifyStateNotFound: return "STATE_NOT_FOUND";
    case kNotifyChildlessIkev2Supported: return "CHILDLESS_IKEV2_SUPPORTED";
    default: return notify_is_error(type) ? "an error" : "a status";
  }
}

// ---- header and payloads

bool parse_header(ConstByteView message, Header* out) {
  ByteReader in(message);
  out->spi_i = (uint64_t{in.be32()} << 32) | in.be32();
  out->spi_r = (uint64_t{in.be32()} << 32) | in.be32();
  out->next_payload = in.u8();
  out->version = in.u8();
  out->exchange = in.u8();
  out->flags = in.u8();
  out->message_id = in.be32();
  out->length = in.be32();
  return in.ok() && (out->version >> 4) == 2 && out->length == message.size();
}

void write_header(const Header& h, uint8_t* out) {
  put64(out, h.spi_i);
  put64(out + 8, h.spi_r);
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
  ByteReader in(data);
  uint8_t type = first;
  while (type != kPayloadNone) {
    const uint8_t next = in.u8();
    const uint8_t flags = in.u8();
    const uint16_t length = in.be16();
    if (!in.ok() || length < 4) [[unlikely]] return false;
    const ConstByteView body = in.take(length - 4u);
    if (!in.ok() || out->count >= Payloads::kMax) [[unlikely]] return false;
    Payload& p = out->items[out->count++];
    p.type = type;
    p.critical = (flags & 0x80) != 0;
    p.next = next;
    p.body = body;
    if (!known_payload(type) && p.critical && !out->unsupported_critical) out->unsupported_critical = type;
    if (type == kPayloadSk || type == kPayloadSkf) return in.at_end();
    type = next;
  }
  return in.at_end();
}

bool ChainBuilder::add(uint8_t type, ConstByteView body, bool critical) { return add2(type, body, ConstByteView()) && (!critical || out_.patch8(out_.size() - body.size() - 3, 0x80)); }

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

// ---- notify

bool parse_notify(ConstByteView body, Notify* out) {
  ByteReader in(body);
  out->protocol = in.u8();
  const uint8_t spi_bytes = in.u8();
  out->type = in.be16();
  out->spi = in.take(spi_bytes);
  out->data = in.rest();
  return in.ok();
}

bool build_notify(ByteBuffer* body, uint8_t protocol, ConstByteView spi, uint16_t type, ConstByteView data) {
  body->clear();
  return spi.size() < 256 && body->put8(protocol) && body->put8(static_cast<uint8_t>(spi.size())) && append16(body, type) && body->append(spi) &&
         body->append(data);
}

// ---- SA payloads

bool parse_sa(ConstByteView body, ProposalsIn* out) {
  out->count = 0;
  ByteReader in(body);
  bool last = false;
  while (!last) {
    const uint8_t more = in.u8();
    in.u8();
    const uint16_t length = in.be16();
    if (!in.ok() || length < 8 || (more != 0 && more != 2)) [[unlikely]] return false;
    last = more == 0;
    ByteReader p(in.take(length - 4u));
    if (!in.ok() || out->count >= ProposalsIn::kMax) [[unlikely]] return false;
    ProposalIn& prop = out->items[out->count++];
    prop = ProposalIn();
    prop.number = p.u8();
    prop.protocol = p.u8();
    prop.spi_bytes = p.u8();
    const uint8_t transforms = p.u8();
    if (!p.ok() || prop.spi_bytes > 8) [[unlikely]] return false;
    if (!p.read_into(ByteView(prop.spi).first(prop.spi_bytes))) [[unlikely]] return false;
    for (uint32_t t = 0; t < transforms; ++t) {
      const uint8_t tmore = p.u8();
      p.u8();
      const uint16_t tlength = p.be16();
      if (!p.ok() || tlength < 8 || (tmore != 0 && tmore != 3) || (tmore == 0) != (t + 1 == transforms)) [[unlikely]] return false;
      ByteReader tr(p.take(tlength - 4u));
      if (!p.ok() || prop.transform_count >= ProposalIn::kMaxTransforms) [[unlikely]] return false;
      ProposalIn::Transform& x = prop.transforms[prop.transform_count++];
      x.type = tr.u8();
      tr.u8();
      x.id = tr.be16();
      while (tr.ok() && !tr.at_end()) {
        const uint16_t attribute = tr.be16();
        if (attribute & 0x8000) {
          const uint16_t value = tr.be16();
          if ((attribute & 0x7FFF) == ikev2_id::kAttributeKeyLength) x.key_bits = value;
          else x.unknown_attribute = true;
        } else {
          const uint16_t alength = tr.be16();
          tr.skip(alength);
          x.unknown_attribute = true;
        }
      }
      if (!tr.ok()) [[unlikely]] return false;
    }
    if (!p.at_end()) [[unlikely]] return false;
  }
  return in.at_end();
}

namespace {

struct TransformOut {
  uint8_t type;
  uint16_t id;
  uint16_t key_bits;
};

bool emit_proposal(ByteBuffer* body, bool last, uint8_t number, uint8_t protocol, ConstByteView spi, const TransformOut* transforms, uint32_t count) {
  uint64_t length = 8 + spi.size();
  for (uint32_t i = 0; i < count; ++i) length += transforms[i].key_bits ? 12 : 8;
  if (length > 0xFFFF || count > 255) [[unlikely]] return false;
  uint8_t head[8] = {static_cast<uint8_t>(last ? 0 : 2), 0, 0, 0, number, protocol, static_cast<uint8_t>(spi.size()), static_cast<uint8_t>(count)};
  put16(head + 2, static_cast<uint32_t>(length));
  if (!body->append(ConstByteView(head)) || !body->append(spi)) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    const TransformOut& t = transforms[i];
    uint8_t x[12] = {static_cast<uint8_t>(i + 1 == count ? 0 : 3), 0, 0, 0, t.type, 0, 0, 0, 0, 0, 0, 0};
    const uint32_t tl = t.key_bits ? 12 : 8;
    put16(x + 2, tl);
    put16(x + 6, t.id);
    if (t.key_bits) {
      put16(x + 8, 0x8000 | ikev2_id::kAttributeKeyLength);
      put16(x + 10, t.key_bits);
    }
    if (!body->append(ConstByteView(x, tl))) [[unlikely]] return false;
  }
  return true;
}

uint16_t key_attribute(Encryption e, uint16_t bits) { return e == Encryption::AesCbc || is_aes_gcm(e) ? bits : 0; }

uint16_t natural_bits(Encryption e, uint16_t attribute) {
  if (e == Encryption::ChaCha20Poly1305) return attribute == 0 ? 256 : 0;
  if (e == Encryption::TripleDesCbc) return attribute == 0 ? 192 : 0;
  return attribute == 128 || attribute == 192 || attribute == 256 ? attribute : 0;
}

}  // namespace

bool build_sa(ByteBuffer* body, uint8_t protocol, const ProposalList& proposals, ConstByteView spi, bool with_groups, bool with_addke) {
  body->clear();
  // The proposals that go out, each with or without its additional key exchanges.
  struct Item {
    uint32_t index;
    bool addke;
  };
  Item items[2 * ProposalList::kMax];
  uint32_t item_count = 0;
  for (uint32_t n = 0; n < proposals.count && n < ProposalList::kMax; ++n) {
    const AdditionalKeOffer& a = proposals.items[n].addke;
    // (ESP without a key exchange, as the child SA of IKE_AUTH: its keys come from SK_d, which the additional key exchanges of the
    // IKE SA already went into, so a proposal goes in without them as it goes in without its groups, RFC 9370 2.2.3)
    if (!a.any() || (protocol != kProtocolIke && !with_groups)) {
      items[item_count++] = Item{n, false};
      continue;
    }
    if (with_addke) items[item_count++] = Item{n, true};
    if (a.all_optional()) items[item_count++] = Item{n, false};
  }
  if (item_count == 0) [[unlikely]] return false;
  for (uint32_t i = 0; i < item_count; ++i) {
    const Proposal& p = proposals.items[items[i].index];
    TransformOut t[5 * Proposal::kMax + 2 + kMaxAdditionalKe * AdditionalKeOffer::kMaxMethods];
    uint32_t count = 0;
    for (uint32_t k = 0; k < p.cipher_count; ++k)
      t[count++] = TransformOut{ikev2_id::kTransformEncr, ikev2_encryption_id(p.ciphers[k].encryption), key_attribute(p.ciphers[k].encryption, p.ciphers[k].key_bits)};
    if (protocol == kProtocolIke)
      for (uint32_t k = 0; k < p.prf_count; ++k) t[count++] = TransformOut{ikev2_id::kTransformPrf, ikev2_prf_id(p.prfs[k]), 0};
    if (!p.aead())
      for (uint32_t k = 0; k < p.integrity_count; ++k) t[count++] = TransformOut{ikev2_id::kTransformInteg, ikev2_integrity_id(p.integrities[k]), 0};
    if (with_groups)
      for (uint32_t k = 0; k < p.group_count; ++k) t[count++] = TransformOut{ikev2_id::kTransformDh, static_cast<uint16_t>(p.groups[k]), 0};
    if (items[i].addke)
      for (uint32_t x = 0; x < kMaxAdditionalKe; ++x)
        for (uint32_t k = 0; k < p.addke.counts[x] && k < AdditionalKeOffer::kMaxMethods; ++k)
          t[count++] = TransformOut{static_cast<uint8_t>(ikev2_id::kTransformAddKe1 + x), p.addke.methods[x][k], 0};
    if (protocol != kProtocolIke) {
      if (p.esn_off || !p.esn_on) t[count++] = TransformOut{ikev2_id::kTransformEsn, 0, 0};
      if (p.esn_on) t[count++] = TransformOut{ikev2_id::kTransformEsn, 1, 0};
    }
    if (!emit_proposal(body, i + 1 == item_count, static_cast<uint8_t>(i + 1), protocol, spi, t, count)) [[unlikely]] return false;
  }
  return true;
}

bool build_sa_chosen(ByteBuffer* body, uint8_t protocol, uint8_t number, const Suite& suite, ConstByteView spi, bool with_group) {
  body->clear();
  TransformOut t[5 + kMaxAdditionalKe];
  uint32_t count = 0;
  t[count++] = TransformOut{ikev2_id::kTransformEncr, ikev2_encryption_id(suite.encryption), key_attribute(suite.encryption, suite.key_bits)};
  if (protocol == kProtocolIke) t[count++] = TransformOut{ikev2_id::kTransformPrf, ikev2_prf_id(suite.prf), 0};
  if (!is_aead(suite.encryption)) t[count++] = TransformOut{ikev2_id::kTransformInteg, ikev2_integrity_id(suite.integrity), 0};
  if (with_group && suite.group != DhGroup::None) t[count++] = TransformOut{ikev2_id::kTransformDh, static_cast<uint16_t>(suite.group), 0};
  for (uint32_t x = 0; x < kMaxAdditionalKe; ++x)
    if ((suite.addke_types >> x) & 1) t[count++] = TransformOut{static_cast<uint8_t>(ikev2_id::kTransformAddKe1 + x), suite.addke[x], 0};
  if (protocol != kProtocolIke) t[count++] = TransformOut{ikev2_id::kTransformEsn, static_cast<uint16_t>(suite.esn ? 1 : 0), 0};
  return emit_proposal(body, true, number, protocol, spi, t, count);
}

namespace {

bool cipher_in(const Proposal& p, Encryption e, uint16_t bits) {
  for (uint32_t i = 0; i < p.cipher_count; ++i)
    if (p.ciphers[i].encryption == e && p.ciphers[i].key_bits == bits) return true;
  return false;
}
template <class T>
bool in_list(const T* list, uint32_t count, T value) {
  for (uint32_t i = 0; i < count; ++i)
    if (list[i] == value) return true;
  return false;
}

}  // namespace

bool accept_chosen(const ProposalsIn& in, uint8_t protocol, const ProposalList& ours, bool need_group, Suite* suite, uint8_t* spi, uint8_t* spi_bytes,
                   bool allow_addke) {
  if (in.count != 1 || in.items[0].protocol != protocol) [[unlikely]] return false;
  const ProposalIn& p = in.items[0];
  Suite s;
  uint32_t encr = 0, prf_n = 0, integ = 0, dh = 0, esn = 0;
  uint32_t addke_n[kMaxAdditionalKe] = {};
  bool bad = false;
  for (uint32_t i = 0; i < p.transform_count; ++i) {
    const ProposalIn::Transform& t = p.transforms[i];
    bad |= t.unknown_attribute;
    switch (t.type) {
      case ikev2_id::kTransformEncr:
        ++encr;
        s.encryption = encryption_from_ikev2(t.id);
        s.key_bits = natural_bits(s.encryption, t.key_bits);
        break;
      case ikev2_id::kTransformPrf:
        ++prf_n;
        s.prf = prf_from_ikev2(t.id);
        break;
      case ikev2_id::kTransformInteg:
        ++integ;
        s.integrity = integrity_from_ikev2(t.id);
        if (t.id == 0) s.integrity = Integrity::None, --integ;   // (NONE, as some send with an AEAD)
        break;
      case ikev2_id::kTransformDh:
        ++dh;
        s.group = static_cast<DhGroup>(t.id);
        if (t.id == 0) --dh;
        break;
      case ikev2_id::kTransformEsn:
        ++esn;
        s.esn = t.id == 1;
        bad |= t.id > 1;
        break;
      default:
        if (allow_addke && t.type >= ikev2_id::kTransformAddKe1 && t.type <= ikev2_id::kTransformAddKe7) {
          const uint32_t x = t.type - ikev2_id::kTransformAddKe1;
          ++addke_n[x];
          s.addke[x] = t.id;
          s.addke_types = static_cast<uint8_t>(s.addke_types | (1u << x));
          bad |= t.id != ikev2_id::kKeNone && !ke_method_known(t.id);
        } else {
          bad = true;
        }
    }
  }
  // RFC 9370 2.2.1: one of each, and no method twice (NONE aside), the main group included.
  for (uint32_t x = 0; x < kMaxAdditionalKe; ++x) {
    bad |= addke_n[x] > 1;
    if (s.addke[x] == ikev2_id::kKeNone) continue;
    bad |= s.addke[x] == static_cast<uint16_t>(s.group);
    for (uint32_t y = x + 1; y < kMaxAdditionalKe; ++y) bad |= s.addke[x] == s.addke[y];
  }
  if (bad || encr != 1 || integ > 1 || dh > 1 || esn > 1 || s.encryption == Encryption::None || s.key_bits == 0) [[unlikely]] return false;
  if (protocol == kProtocolIke && (prf_n != 1 || s.prf == Prf::None || dh != 1 || esn != 0)) [[unlikely]] return false;
  if (protocol != kProtocolIke && prf_n != 0) [[unlikely]] return false;
  if (is_aead(s.encryption) ? integ != 0 : (integ != 1 || s.integrity == Integrity::None)) [[unlikely]] return false;
  if (need_group && dh != 1) [[unlikely]] return false;
  if (dh == 1 && !ike_group_known(s.group)) [[unlikely]] return false;
  for (uint32_t n = 0; n < ours.count; ++n) {
    const Proposal& o = ours.items[n];
    if (!cipher_in(o, s.encryption, s.key_bits)) continue;
    if (!is_aead(s.encryption) && !in_list(o.integrities, o.integrity_count, s.integrity)) continue;
    if (protocol == kProtocolIke && !in_list(o.prfs, o.prf_count, s.prf)) continue;
    if (dh == 1 && !in_list(o.groups, o.group_count, s.group)) continue;
    if (protocol != kProtocolIke && (s.esn ? !o.esn_on : !(o.esn_off || !o.esn_on))) continue;
    // (ESP without a key exchange, the child SA of IKE_AUTH: the proposal went without its additional key exchanges, and none may
    // come back)
    const bool child_without_ke = protocol != kProtocolIke && dh == 0;
    bool addke_fits = !child_without_ke || s.addke_types == 0;
    for (uint32_t x = 0; x < kMaxAdditionalKe && !child_without_ke; ++x) {
      addke_fits &= o.addke.allows(x, s.addke[x]);
      addke_fits &= !((s.addke_types >> x) & 1) || o.addke.counts[x] != 0;   // (an answer for a type that was not offered)
    }
    if (!addke_fits) continue;
    *suite = s;
    *spi_bytes = p.spi_bytes;
    ByteView(spi, 8).first(p.spi_bytes).copy_from(ConstByteView(p.spi, p.spi_bytes));
    return true;
  }
  return false;
}

bool select_proposal(const ProposalsIn& in, uint8_t protocol, const ProposalList& ours, bool group_needed, Suite* suite, const ProposalIn** chosen) {
  for (uint32_t pi = 0; pi < in.count; ++pi) {
    const ProposalIn& p = in.items[pi];
    if (p.protocol != protocol) continue;
    for (uint32_t n = 0; n < ours.count; ++n) {
      const Proposal& o = ours.items[n];
      Suite s;
      bool have_encr = false, have_prf = false, have_integ = false, have_group = false, have_esn = false, offered_group = false, offered_esn = false;
      bool none_group = false;
      uint8_t addke_types = 0;
      for (uint32_t i = 0; i < p.transform_count; ++i) {
        const ProposalIn::Transform& t = p.transforms[i];
        if (t.unknown_attribute) continue;
        if (t.type == ikev2_id::kTransformEncr && !have_encr) {
          const Encryption e = encryption_from_ikev2(t.id);
          const uint16_t bits = natural_bits(e, t.key_bits);
          if (e != Encryption::None && bits && cipher_in(o, e, bits)) {
            s.encryption = e;
            s.key_bits = bits;
            have_encr = true;
          }
        } else if (t.type == ikev2_id::kTransformPrf && !have_prf) {
          const Prf f = prf_from_ikev2(t.id);
          if (f != Prf::None && in_list(o.prfs, o.prf_count, f)) s.prf = f, have_prf = true;
        } else if (t.type == ikev2_id::kTransformInteg && !have_integ) {
          const Integrity g = integrity_from_ikev2(t.id);
          if (g != Integrity::None && in_list(o.integrities, o.integrity_count, g)) s.integrity = g, have_integ = true;
        } else if (t.type == ikev2_id::kTransformDh) {
          offered_group = true;
          if (t.id == 0) none_group = true;
          const DhGroup g = static_cast<DhGroup>(t.id);
          if (!have_group && t.id != 0 && ike_group_known(g) && in_list(o.groups, o.group_count, g)) s.group = g, have_group = true;
        } else if (t.type == ikev2_id::kTransformEsn) {
          offered_esn = true;
          if (!have_esn && ((t.id == 1 && o.esn_on) || (t.id == 0 && (o.esn_off || !o.esn_on)))) s.esn = t.id == 1, have_esn = true;
        } else if (t.type >= ikev2_id::kTransformAddKe1 && t.type <= ikev2_id::kTransformAddKe7) {
          addke_types = static_cast<uint8_t>(addke_types | (1u << (t.type - ikev2_id::kTransformAddKe1)));
        }
      }
      if (!have_encr) continue;
      // The additional key exchanges (RFC 9370 2.2.1, 2.2.4): for each type the peer offered, its first method that this proposal
      // allows and that repeats neither the main group nor an earlier choice (NONE aside); a type it did not offer counts as NONE.
      // Without a key exchange (group_needed false) only NONE can be taken.
      bool addke_fits = true;
      for (uint32_t x = 0; x < kMaxAdditionalKe && addke_fits; ++x) {
        if (!((addke_types >> x) & 1)) {
          addke_fits = o.addke.allows(x, ikev2_id::kKeNone);
          continue;
        }
        bool picked = false;
        for (uint32_t i = 0; i < p.transform_count && !picked; ++i) {
          const ProposalIn::Transform& t = p.transforms[i];
          if (t.unknown_attribute || t.type != ikev2_id::kTransformAddKe1 + x || !o.addke.allows(x, t.id)) continue;
          if (t.id != ikev2_id::kKeNone) {
            if (!group_needed || !have_group || !ke_method_known(t.id) || t.id == static_cast<uint16_t>(s.group)) continue;
            bool repeated = false;
            for (uint32_t y = 0; y < x; ++y) repeated |= s.addke[y] == t.id;
            if (repeated) continue;
          }
          s.addke[x] = t.id;
          picked = true;
        }
        addke_fits = picked;
      }
      if (!addke_fits) continue;
      s.addke_types = addke_types;
      if (!is_aead(s.encryption) && !have_integ) continue;
      if (protocol == kProtocolIke && !have_prf) continue;
      if (group_needed && !have_group) continue;
      if (!group_needed && offered_group && !none_group && protocol != kProtocolIke) continue;   // (PFS asked for, but no KE came)
      if (!group_needed) s.group = DhGroup::None;
      if (protocol != kProtocolIke && offered_esn && !have_esn) continue;
      *suite = s;
      *chosen = &p;
      return true;
    }
  }
  return false;
}

// ---- IKE_INTERMEDIATE

bool intermediate_auth(Prf p, ConstByteView sk_p, ConstByteView previous, ConstByteView header, uint8_t sk_flags, uint8_t first, ConstByteView plain,
                       uint8_t* out) {
  if (header.size() != kHeaderBytes || plain.size() > 0xFFFFu - 4) [[unlikely]] return false;
  uint8_t a[kHeaderBytes + 4];
  ByteView(a).first(kHeaderBytes).copy_from(header);
  a[16] = kPayloadSk;
  put32(a + 24, static_cast<uint32_t>(kHeaderBytes + 4 + plain.size()));
  a[28] = first;
  a[29] = sk_flags;
  put16(a + 30, static_cast<uint32_t>(4 + plain.size()));
  prf_parts(p, sk_p, previous, ConstByteView(a), plain, {}, out);
  return true;
}

// ---- traffic selectors

bool parse_ts(ConstByteView body, TrafficSelectors* out) {
  out->count = 0;
  ByteReader in(body);
  const uint8_t n = in.u8();
  in.skip(3);
  for (uint32_t i = 0; i < n; ++i) {
    const uint8_t type = in.u8();
    const uint8_t protocol = in.u8();
    const uint16_t length = in.be16();
    if (!in.ok() || length < 8) [[unlikely]] return false;
    ByteReader ts(in.take(length - 4u));
    if (!in.ok()) [[unlikely]] return false;
    if (type != kTsIpv4 && type != kTsIpv6) continue;   // (other kinds - Fibre Channel, security labels - are not carried here)
    const uint32_t a = type == kTsIpv4 ? 4 : 16;
    if (length != 8 + 2 * a || out->count >= TrafficSelectors::kMax) [[unlikely]] return false;
    TrafficSelector& s = out->items[out->count++];
    s.v6 = type == kTsIpv6;
    s.protocol = protocol;
    s.start_port = ts.be16();
    s.end_port = ts.be16();
    ts.read_into(ByteView(s.start).first(a));
    ts.read_into(ByteView(s.end).first(a));
    if (!ts.ok()) [[unlikely]] return false;
  }
  return in.at_end();
}

bool build_ts(ByteBuffer* body, const TrafficSelectors& selectors) {
  body->clear();
  if (selectors.count > 255) [[unlikely]] return false;
  if (!body->put8(static_cast<uint8_t>(selectors.count)) || !body->put_zeros(3)) [[unlikely]] return false;
  for (uint32_t i = 0; i < selectors.count; ++i) {
    const TrafficSelector& s = selectors.items[i];
    const uint32_t a = s.v6 ? 16 : 4;
    if (!body->put8(s.v6 ? kTsIpv6 : kTsIpv4) || !body->put8(s.protocol) || !append16(body, 8 + 2 * a) || !append16(body, s.start_port) ||
        !append16(body, s.end_port) || !body->append(ConstByteView(s.start, a)) || !body->append(ConstByteView(s.end, a))) [[unlikely]]
      return false;
  }
  return true;
}

TrafficSelectors all_traffic(bool v4, bool v6) {
  TrafficSelectors t;
  if (v4) {
    TrafficSelector& s = t.items[t.count++];
    for (uint32_t i = 0; i < 4; ++i) s.end[i] = 0xFF;
  }
  if (v6) {
    TrafficSelector& s = t.items[t.count++];
    s.v6 = true;
    for (uint8_t& b : s.end) b = 0xFF;
  }
  return t;
}

int32_t range_to_prefixes(const TrafficSelector& ts, IpPrefix* out, uint32_t capacity) {
  using U = unsigned __int128;
  const uint32_t width = ts.v6 ? 128 : 32, bytes = ts.v6 ? 16 : 4;
  U s = 0, e = 0;
  for (uint32_t i = 0; i < bytes; ++i) {
    s = (s << 8) | ts.start[i];
    e = (e << 8) | ts.end[i];
  }
  if (s > e) return 0;
  const U max = ts.v6 ? ~U(0) : U(0xFFFFFFFFu);
  uint32_t added = 0;
  while (true) {
    // The largest aligned block at s that ends at or before e.
    uint32_t bits = 0;
    while (bits < width) {
      const uint32_t next = bits + 1;
      if (next == width) {
        if (s == 0 && e == max) bits = width;
        break;
      }
      const U next_size = U(1) << next;
      if ((s & (next_size - 1)) != 0 || e - s < next_size - 1) break;
      bits = next;
    }
    if (added >= capacity) return -1;
    IpPrefix& p = out[added++];
    p.length = static_cast<uint8_t>(width - bits);
    p.address.v6 = ts.v6;
    if (ts.v6) {
      for (uint32_t i = 0; i < 16; ++i) p.address.ipv6.bytes[i] = static_cast<uint8_t>(s >> (8 * (15 - i)));
    } else {
      p.address.ipv4 = Ipv4Address::from_value(static_cast<uint32_t>(s));
    }
    if (bits == width) break;
    const U last = s + ((U(1) << bits) - 1);
    if (last >= e) break;
    s = last + 1;
  }
  return static_cast<int32_t>(added);
}

// ---- the Encrypted payload

bool Datagrams::add(ConstByteView datagram) {
  ByteView space = add_space(datagram.size());
  if (space.empty() && !datagram.empty()) return false;
  space.copy_from(datagram);
  return true;
}

ByteView Datagrams::add_space(uint64_t size) {
  if (count_ >= kMax || size == 0 || size > 0xFFFF) [[unlikely]] return ByteView();
  const uint64_t at = bytes_.size();
  if (!bytes_.put_zeros(size)) [[unlikely]] return ByteView();
  offsets_[count_] = static_cast<uint32_t>(at);
  offsets_[count_ + 1] = static_cast<uint32_t>(at + size);
  ++count_;
  return bytes_.writable_view().subview(at, size);
}

ConstByteView Datagrams::at(uint32_t i) const {
  if (i >= count_) return ConstByteView();
  return bytes_.view().subview(offsets_[i], offsets_[i + 1] - offsets_[i]);
}

namespace {

// Writes one encrypted message (SK, or one SKF fragment when `total` > 0) of the plaintext piece `piece`.
bool seal_one(const Header& header, uint8_t first, ConstByteView piece, uint16_t number, uint16_t total, const SkKeys& keys, crypto::IRandom& random,
              Datagrams* out) {
  const bool fragment = total > 0;
  const uint32_t iv = keys.cipher.iv_bytes(), icv = keys.icv_bytes(), block = keys.cipher.block_bytes();
  const uint64_t plain = piece.size() + 1;
  const uint32_t pad = static_cast<uint32_t>((block - plain % block) % block);
  const uint64_t ct = plain + pad;
  const uint32_t sk_header = fragment ? 8 : 4;
  const uint64_t total_bytes = kHeaderBytes + sk_header + iv + ct + icv;
  ByteView m = out->add_space(total_bytes);
  if (m.empty()) [[unlikely]] return false;
  Header h = header;
  h.next_payload = fragment ? kPayloadSkf : kPayloadSk;
  h.length = static_cast<uint32_t>(total_bytes);
  write_header(h, m.data());
  uint8_t* g = m.subview(kHeaderBytes, sk_header).data();
  g[0] = fragment && number != 1 ? kPayloadNone : first;
  g[1] = 0;
  put16(g + 2, static_cast<uint32_t>(total_bytes - kHeaderBytes));
  if (fragment) {
    put16(g + 4, number);
    put16(g + 6, total);
  }
  const uint64_t iv_at = kHeaderBytes + sk_header;
  if (!random.fill(m.subview(iv_at, iv))) [[unlikely]] return false;
  ByteView body = m.subview(iv_at + iv, ct);
  body.first(piece.size()).copy_from(piece);
  body.subview(piece.size(), pad).fill(0);
  body[ct - 1] = static_cast<uint8_t>(pad);
  if (keys.cipher.aead()) {
    keys.cipher.seal(m.subview(iv_at, 8).data(), ConstByteView(m.first(iv_at)), body, m.subview(iv_at + iv + ct, icv));
  } else {
    keys.cipher.cbc(m.subview(iv_at, iv).data(), body, false);
    keys.mac.compute(ConstByteView(m.first(iv_at + iv + ct)), ConstByteView(), m.subview(iv_at + iv + ct, icv).data());
  }
  return true;
}

}  // namespace

bool seal(const Header& header, uint8_t first, ConstByteView inner, const SkKeys& keys, crypto::IRandom& random, uint32_t fragment_limit, Datagrams* out) {
  out->clear();
  const uint32_t iv = keys.cipher.iv_bytes(), icv = keys.icv_bytes(), block = keys.cipher.block_bytes();
  const uint64_t whole = kHeaderBytes + 4 + iv + (inner.size() + 1 + block - 1) / block * block + icv;
  if (fragment_limit == 0 || whole <= fragment_limit) return seal_one(header, first, inner, 0, 0, keys, random, out);
  const uint64_t overhead = kHeaderBytes + 8 + iv + icv;
  if (fragment_limit <= overhead + block) [[unlikely]] return false;
  const uint64_t room = (fragment_limit - overhead) / block * block;
  const uint64_t piece = room - 1;
  const uint64_t count = (inner.size() + piece - 1) / piece;
  if (count == 0 || count > Datagrams::kMax) [[unlikely]] return false;
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t at = i * piece;
    const uint64_t n = inner.size() - at < piece ? inner.size() - at : piece;
    if (!seal_one(header, first, inner.subview(at, n), static_cast<uint16_t>(i + 1), static_cast<uint16_t>(count), keys, random, out)) [[unlikely]] return false;
  }
  return true;
}

bool open(ConstByteView message, const Payload& sk, const SkKeys& keys, ByteBuffer* plain) {
  // (`sk.body` lies inside `message`: its offset is the distance between the two.)
  if (sk.body.data() < message.data() || sk.body.data() + sk.body.size() != message.data() + message.size()) [[unlikely]] return false;
  const uint64_t body_at = static_cast<uint64_t>(sk.body.data() - message.data());
  const bool fragment = sk.type == kPayloadSkf;
  const uint64_t iv_at = body_at + (fragment ? 4 : 0);
  const uint32_t iv = keys.cipher.iv_bytes(), icv = keys.icv_bytes(), block = keys.cipher.block_bytes();
  if (iv_at + iv + icv + 1 > message.size() || body_at < kHeaderBytes + 4) [[unlikely]] return false;
  const uint64_t ct = message.size() - iv_at - iv - icv;
  if (ct == 0 || ct % block != 0) [[unlikely]] return false;
  const uint64_t start = plain->size();
  if (!plain->append(message.subview(iv_at + iv, ct))) [[unlikely]] return false;
  ByteView body = plain->writable_view().subview(start, ct);
  if (keys.cipher.aead()) {
    if (!keys.cipher.open(message.subview(iv_at, 8).data(), message.first(iv_at), body, message.subview(iv_at + iv + ct, icv))) [[unlikely]] {
      plain->truncate(start);
      return false;
    }
  } else {
    if (!keys.mac.verify(message.first(iv_at + iv + ct), ConstByteView(), message.subview(iv_at + iv + ct, icv))) [[unlikely]] {
      plain->truncate(start);
      return false;
    }
    keys.cipher.cbc(message.subview(iv_at, iv).data(), body, true);
  }
  const uint8_t pad = body[ct - 1];
  if (uint64_t{pad} + 1 > ct) [[unlikely]] {
    plain->truncate(start);
    return false;
  }
  plain->truncate(start + ct - 1 - pad);
  return true;
}

void FragmentAssembly::reset() {
  store_.clear();
  active_ = false;
  have_ = 0;
  total_ = 0;
}

int FragmentAssembly::add(uint32_t message_id, bool response, uint16_t number, uint16_t total, uint8_t next, ConstByteView piece, ByteBuffer* joined,
                          uint8_t* first) {
  if (total == 0 || total > kMaxFragments || number == 0 || number > total) [[unlikely]] return -1;
  if (active_ && (message_id != message_id_ || response != response_)) reset();
  if (active_ && total != total_) {
    if (total < total_) return 0;   // (RFC 7383 2.6.2: a smaller total is from an older try; the larger one wins)
    reset();
  }
  if (!active_) {
    active_ = true;
    response_ = response;
    message_id_ = message_id;
    total_ = total;
    first_ = 0;
  }
  const uint64_t bit = uint64_t{1} << (number - 1);
  if (have_ & bit) return 0;
  if (store_.size() + piece.size() > kMaxBytes) [[unlikely]] {
    reset();
    return -1;
  }
  offsets_[number - 1] = static_cast<uint32_t>(store_.size());
  lengths_[number - 1] = static_cast<uint32_t>(piece.size());
  if (!store_.append(piece)) [[unlikely]] {
    reset();
    return -1;
  }
  if (number == 1) first_ = next;
  have_ |= bit;
  if (static_cast<uint32_t>(__builtin_popcountll(have_)) != total_) return 0;
  joined->clear();
  for (uint32_t i = 0; i < total_; ++i)
    if (!joined->append(store_.view().subview(offsets_[i], lengths_[i]))) [[unlikely]] {
      reset();
      return -1;
    }
  *first = first_;
  reset();
  return 1;
}

}  // namespace network::vpn::ipsec::ikev2
