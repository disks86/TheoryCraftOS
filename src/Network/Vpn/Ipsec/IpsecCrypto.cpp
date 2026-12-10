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

#include "Network/Vpn/Ipsec/IpsecCrypto.hpp"
#include "Crypto/BigInt.hpp"
#include "Crypto/Ecc.hpp"

namespace network::vpn::ipsec {

void wipe_bytes(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}

// ---- algorithm facts

bool is_aes_gcm(Encryption e) { return e == Encryption::AesGcm16 || e == Encryption::AesGcm12 || e == Encryption::AesGcm8; }
bool is_aead(Encryption e) { return is_aes_gcm(e) || e == Encryption::ChaCha20Poly1305; }
uint32_t aead_icv_bytes(Encryption e) {
  return e == Encryption::AesGcm16 || e == Encryption::ChaCha20Poly1305 ? 16 : e == Encryption::AesGcm12 ? 12 : e == Encryption::AesGcm8 ? 8 : 0;
}

uint32_t encryption_key_bytes(Encryption e, uint16_t key_bits) {
  switch (e) {
    case Encryption::AesCbc: return key_bits / 8u;
    case Encryption::AesGcm16:
    case Encryption::AesGcm12:
    case Encryption::AesGcm8: return key_bits / 8u + 4u;
    case Encryption::ChaCha20Poly1305: return 36;
    case Encryption::TripleDesCbc: return 24;
    case Encryption::None: return 0;
  }
  return 0;
}

uint32_t integrity_key_bytes(Integrity i) {
  constexpr uint8_t kBytes[] = {0, 20, 32, 48, 64, 16};   // (HMAC-MD5-96: a 128-bit key, RFC 2403 3)
  return static_cast<uint32_t>(i) < sizeof kBytes ? kBytes[static_cast<uint32_t>(i)] : 0;
}
uint32_t integrity_icv_bytes(Integrity i) {
  constexpr uint8_t kBytes[] = {0, 12, 16, 24, 32, 12};
  return static_cast<uint32_t>(i) < sizeof kBytes ? kBytes[static_cast<uint32_t>(i)] : 0;
}
static crypto::HashKind integrity_hash(Integrity i) {
  return i == Integrity::HmacSha1_96 ? crypto::HashKind::Sha1 : i == Integrity::HmacSha384_192 ? crypto::HashKind::Sha384
       : i == Integrity::HmacSha512_256 ? crypto::HashKind::Sha512 : i == Integrity::HmacMd5_96 ? crypto::HashKind::Md5 : crypto::HashKind::Sha256;
}
crypto::HashKind prf_hash(Prf p) {
  return p == Prf::HmacSha1 ? crypto::HashKind::Sha1 : p == Prf::HmacSha384 ? crypto::HashKind::Sha384 : p == Prf::HmacSha512 ? crypto::HashKind::Sha512
                                                                                                                              : crypto::HashKind::Sha256;
}
uint32_t prf_bytes(Prf p) { return p == Prf::None ? 0 : crypto::hash_size(prf_hash(p)); }

bool dh_group_known(DhGroup g) {
  return g == DhGroup::Modp1024 || g == DhGroup::Modp1536 || g == DhGroup::Modp2048 || g == DhGroup::Modp3072 || g == DhGroup::Modp4096 ||
         g == DhGroup::Ecp256 || g == DhGroup::Ecp384 || g == DhGroup::Ecp521 || g == DhGroup::Curve25519;
}
bool ike_group_known(DhGroup g) { return dh_group_known(g) || g == DhGroup::MlKem512 || g == DhGroup::MlKem768 || g == DhGroup::MlKem1024; }
uint32_t dh_public_bytes(DhGroup g) {
  switch (g) {
    case DhGroup::Modp1024: return 128;
    case DhGroup::Modp1536: return 192;
    case DhGroup::Modp2048: return 256;
    case DhGroup::Modp3072: return 384;
    case DhGroup::Modp4096: return 512;
    case DhGroup::Ecp256: return 64;
    case DhGroup::Ecp384: return 96;
    case DhGroup::Ecp521: return 132;
    case DhGroup::Curve25519: return 32;
    case DhGroup::MlKem512:
    case DhGroup::MlKem768:
    case DhGroup::MlKem1024:
    case DhGroup::None: return 0;
  }
  return 0;
}
uint32_t dh_shared_bytes(DhGroup g) {
  switch (g) {
    case DhGroup::Modp1024: return 128;
    case DhGroup::Modp1536: return 192;
    case DhGroup::Modp2048: return 256;
    case DhGroup::Modp3072: return 384;
    case DhGroup::Modp4096: return 512;
    case DhGroup::Ecp256: return 32;
    case DhGroup::Ecp384: return 48;
    case DhGroup::Ecp521: return 66;
    case DhGroup::Curve25519: return 32;
    case DhGroup::MlKem512:
    case DhGroup::MlKem768:
    case DhGroup::MlKem1024:
    case DhGroup::None: return 0;
  }
  return 0;
}

const char* encryption_name(Encryption e, uint16_t key_bits) {
  switch (e) {
    case Encryption::AesCbc: return key_bits == 128 ? "AES-128-CBC" : key_bits == 192 ? "AES-192-CBC" : "AES-256-CBC";
    case Encryption::AesGcm16: return key_bits == 128 ? "AES-128-GCM" : key_bits == 192 ? "AES-192-GCM" : "AES-256-GCM";
    case Encryption::AesGcm12: return key_bits == 128 ? "AES-128-GCM-12" : key_bits == 192 ? "AES-192-GCM-12" : "AES-256-GCM-12";
    case Encryption::AesGcm8: return key_bits == 128 ? "AES-128-GCM-8" : key_bits == 192 ? "AES-192-GCM-8" : "AES-256-GCM-8";
    case Encryption::ChaCha20Poly1305: return "ChaCha20-Poly1305";
    case Encryption::TripleDesCbc: return "3DES-CBC";
    case Encryption::None: return "none";
  }
  return "none";
}
const char* integrity_name(Integrity i) {
  constexpr const char* kNames[] = {"none", "HMAC-SHA1-96", "HMAC-SHA256-128", "HMAC-SHA384-192", "HMAC-SHA512-256", "HMAC-MD5-96"};
  return static_cast<uint32_t>(i) < sizeof kNames / sizeof kNames[0] ? kNames[static_cast<uint32_t>(i)] : "none";
}
const char* prf_name(Prf p) {
  constexpr const char* kNames[] = {"none", "PRF-HMAC-SHA1", "PRF-HMAC-SHA256", "PRF-HMAC-SHA384", "PRF-HMAC-SHA512"};
  return static_cast<uint32_t>(p) < 5 ? kNames[static_cast<uint32_t>(p)] : "none";
}
const char* dh_name(DhGroup g) {
  switch (g) {
    case DhGroup::Modp1024: return "MODP-1024";
    case DhGroup::Modp1536: return "MODP-1536";
    case DhGroup::Modp2048: return "MODP-2048";
    case DhGroup::Modp3072: return "MODP-3072";
    case DhGroup::Modp4096: return "MODP-4096";
    case DhGroup::Ecp256: return "ECP-256";
    case DhGroup::Ecp384: return "ECP-384";
    case DhGroup::Ecp521: return "ECP-521";
    case DhGroup::Curve25519: return "Curve25519";
    case DhGroup::MlKem512: return "ML-KEM-512";
    case DhGroup::MlKem768: return "ML-KEM-768";
    case DhGroup::MlKem1024: return "ML-KEM-1024";
    case DhGroup::None: return "none";
  }
  return "none";
}

uint16_t ikev2_encryption_id(Encryption e) {
  switch (e) {
    case Encryption::AesCbc: return ikev2_id::kEncrAesCbc;
    case Encryption::AesGcm16: return ikev2_id::kEncrAesGcm16;
    case Encryption::AesGcm12: return ikev2_id::kEncrAesGcm12;
    case Encryption::AesGcm8: return ikev2_id::kEncrAesGcm8;
    case Encryption::ChaCha20Poly1305: return ikev2_id::kEncrChaCha20Poly1305;
    case Encryption::TripleDesCbc: return ikev2_id::kEncr3Des;
    case Encryption::None: return 0;
  }
  return 0;
}
uint16_t ikev2_prf_id(Prf p) {
  constexpr uint16_t kIds[] = {0, ikev2_id::kPrfHmacSha1, ikev2_id::kPrfHmacSha256, ikev2_id::kPrfHmacSha384, ikev2_id::kPrfHmacSha512};
  return static_cast<uint32_t>(p) < 5 ? kIds[static_cast<uint32_t>(p)] : 0;
}
uint16_t ikev2_integrity_id(Integrity i) {
  constexpr uint16_t kIds[] = {0, ikev2_id::kIntegSha1_96, ikev2_id::kIntegSha256_128, ikev2_id::kIntegSha384_192, ikev2_id::kIntegSha512_256};
  return static_cast<uint32_t>(i) < 5 ? kIds[static_cast<uint32_t>(i)] : 0;
}
Encryption encryption_from_ikev2(uint16_t id) {
  return id == ikev2_id::kEncrAesCbc ? Encryption::AesCbc : id == ikev2_id::kEncrAesGcm16 ? Encryption::AesGcm16
       : id == ikev2_id::kEncrAesGcm12 ? Encryption::AesGcm12 : id == ikev2_id::kEncrAesGcm8 ? Encryption::AesGcm8
       : id == ikev2_id::kEncrChaCha20Poly1305 ? Encryption::ChaCha20Poly1305 : id == ikev2_id::kEncr3Des ? Encryption::TripleDesCbc : Encryption::None;
}
Prf prf_from_ikev2(uint16_t id) {
  return id == ikev2_id::kPrfHmacSha1 ? Prf::HmacSha1 : id == ikev2_id::kPrfHmacSha256 ? Prf::HmacSha256 : id == ikev2_id::kPrfHmacSha384 ? Prf::HmacSha384
       : id == ikev2_id::kPrfHmacSha512 ? Prf::HmacSha512 : Prf::None;
}
Integrity integrity_from_ikev2(uint16_t id) {
  return id == ikev2_id::kIntegSha1_96 ? Integrity::HmacSha1_96 : id == ikev2_id::kIntegSha256_128 ? Integrity::HmacSha256_128
       : id == ikev2_id::kIntegSha384_192 ? Integrity::HmacSha384_192 : id == ikev2_id::kIntegSha512_256 ? Integrity::HmacSha512_256 : Integrity::None;
}

// ---- proposals

namespace {

template <class T>
void add_unique(T* list, uint32_t* count, T value) {
  for (uint32_t i = 0; i < *count; ++i)
    if (list[i] == value) return;
  if (*count < Proposal::kMax) list[(*count)++] = value;
}
void add_cipher(Proposal* p, Encryption e, uint16_t bits) {
  for (uint32_t i = 0; i < p->cipher_count; ++i)
    if (p->ciphers[i].encryption == e && p->ciphers[i].key_bits == bits) return;
  if (p->cipher_count < Proposal::kMax) p->ciphers[p->cipher_count++] = Proposal::Cipher{e, bits};
}

struct NamedCipher {
  const char* name;
  Encryption encryption;
  uint16_t bits;
};
constexpr NamedCipher kCiphers[] = {
    {"aes128", Encryption::AesCbc, 128}, {"aes192", Encryption::AesCbc, 192}, {"aes256", Encryption::AesCbc, 256},
    {"aes", Encryption::AesCbc, 128}, {"aes128gcm16", Encryption::AesGcm16, 128}, {"aes192gcm16", Encryption::AesGcm16, 192},
    {"aes256gcm16", Encryption::AesGcm16, 256}, {"aes128gcm", Encryption::AesGcm16, 128}, {"aes192gcm", Encryption::AesGcm16, 192},
    {"aes256gcm", Encryption::AesGcm16, 256}, {"chacha20poly1305", Encryption::ChaCha20Poly1305, 256}, {"3des", Encryption::TripleDesCbc, 192},
    {"aes128gcm12", Encryption::AesGcm12, 128}, {"aes192gcm12", Encryption::AesGcm12, 192}, {"aes256gcm12", Encryption::AesGcm12, 256},
    {"aes128gcm8", Encryption::AesGcm8, 128}, {"aes192gcm8", Encryption::AesGcm8, 192}, {"aes256gcm8", Encryption::AesGcm8, 256},
};
struct NamedIntegrity {
  const char* name;
  Integrity integrity;
  Prf prf;
};
constexpr NamedIntegrity kIntegrities[] = {
    {"sha1", Integrity::HmacSha1_96, Prf::HmacSha1}, {"sha", Integrity::HmacSha1_96, Prf::HmacSha1},
    {"sha256", Integrity::HmacSha256_128, Prf::HmacSha256}, {"sha2_256", Integrity::HmacSha256_128, Prf::HmacSha256},
    {"sha384", Integrity::HmacSha384_192, Prf::HmacSha384}, {"sha2_384", Integrity::HmacSha384_192, Prf::HmacSha384},
    {"sha512", Integrity::HmacSha512_256, Prf::HmacSha512}, {"sha2_512", Integrity::HmacSha512_256, Prf::HmacSha512},
};
struct NamedPrf {
  const char* name;
  Prf prf;
};
constexpr NamedPrf kPrfs[] = {{"prfsha1", Prf::HmacSha1}, {"prfsha256", Prf::HmacSha256}, {"prfsha384", Prf::HmacSha384}, {"prfsha512", Prf::HmacSha512}};
struct NamedGroup {
  const char* name;
  DhGroup group;
};
constexpr NamedGroup kGroups[] = {{"modp1024", DhGroup::Modp1024}, {"modp1536", DhGroup::Modp1536}, {"modp2048", DhGroup::Modp2048},
                                  {"modp3072", DhGroup::Modp3072}, {"modp4096", DhGroup::Modp4096}, {"ecp256", DhGroup::Ecp256},
                                  {"ecp384", DhGroup::Ecp384}, {"ecp521", DhGroup::Ecp521}, {"curve25519", DhGroup::Curve25519},
                                  {"x25519", DhGroup::Curve25519}};

struct NamedKem {
  const char* name;
  uint16_t method;
};
constexpr NamedKem kKems[] = {{"mlkem512", ikev2_id::kKeMlKem512}, {"mlkem768", ikev2_id::kKeMlKem768}, {"mlkem1024", ikev2_id::kKeMlKem1024},
                              {"none", ikev2_id::kKeNone}};

// The method of a "ke<n>_" token: ML-KEM, NONE or a group.
uint16_t additional_ke_method(StringView name, bool* known) {
  for (const NamedKem& k : kKems)
    if (name.equals_ignore_case(k.name)) {
      *known = true;
      return k.method;
    }
  for (const NamedGroup& g : kGroups)
    if (name.equals_ignore_case(g.name)) {
      *known = true;
      return static_cast<uint16_t>(g.group);
    }
  *known = false;
  return 0;
}

bool parse_one(StringView text, ProposalKind kind, bool ikev1, Proposal* out, const char** why) {
  *out = Proposal();
  out->esn_off = false;
  bool esn_given = false;
  Integrity integ_tokens[Proposal::kMax] = {};
  uint32_t integ_count = 0;
  Prf implied_prfs[Proposal::kMax] = {};
  uint32_t implied_count = 0;
  StringView rest = text;
  StringView token;
  while (!rest.empty()) {
    rest.next_token('-', &token);
    token = token.trimmed();
    if (token.empty()) continue;
    bool known = false;
    for (const NamedCipher& c : kCiphers)
      if (token.equals_ignore_case(c.name)) {
        add_cipher(out, c.encryption, c.bits);
        known = true;
      }
    for (const NamedIntegrity& i : kIntegrities)
      if (token.equals_ignore_case(i.name)) {
        add_unique(integ_tokens, &integ_count, i.integrity);
        add_unique(implied_prfs, &implied_count, i.prf);
        known = true;
      }
    for (const NamedPrf& p : kPrfs)
      if (token.equals_ignore_case(p.name)) {
        add_unique(out->prfs, &out->prf_count, p.prf);
        known = true;
      }
    for (const NamedGroup& g : kGroups)
      if (token.equals_ignore_case(g.name)) {
        add_unique(out->groups, &out->group_count, g.group);
        known = true;
      }
    // ML-KEM as the main key exchange (draft-ietf-ipsecme-ikev2-mlkem 2.1), IKEv2 only.
    for (const NamedKem& k : kKems)
      if (k.method != ikev2_id::kKeNone && token.equals_ignore_case(k.name)) {
        if (ikev1) [[unlikely]] {
          *why = "IKEv1 has no ML-KEM key exchange";
          return false;
        }
        add_unique(out->groups, &out->group_count, static_cast<DhGroup>(k.method));
        known = true;
      }
    if (token.equals_ignore_case("esn")) {
      out->esn_on = true;
      esn_given = known = true;
    } else if (token.equals_ignore_case("noesn")) {
      out->esn_off = true;
      esn_given = known = true;
    }
    // RFC 9370: "ke<n>_<method>" for ADDKE n.
    if (!known && token.size() > 4 && (token[0] == 'k' || token[0] == 'K') && (token[1] == 'e' || token[1] == 'E') && token[3] == '_' &&
        static_cast<uint8_t>(token[2] - '1') < kMaxAdditionalKe) {
      if (ikev1) [[unlikely]] {
        *why = "IKEv1 has no additional key exchanges";
        return false;
      }
      const uint16_t method = additional_ke_method(token.substr(4), &known);
      if (known) {
        const uint32_t index = static_cast<uint32_t>(token[2] - '1');
        add_unique(out->addke.methods[index], &out->addke.counts[index], method);
      }
    }
    if (!known) [[unlikely]] {
      *why = "unknown algorithm in a proposal";
      return false;
    }
  }
  // (An additional key exchange whose only choice is NONE is not offered at all.)
  for (uint32_t i = 0; i < kMaxAdditionalKe; ++i)
    if (out->addke.counts[i] == 1 && out->addke.methods[i][0] == ikev2_id::kKeNone) out->addke.counts[i] = 0;
  if (!esn_given) out->esn_off = true;
  if (out->cipher_count == 0) [[unlikely]] {
    *why = "a proposal names no cipher";
    return false;
  }
  bool any_aead = false, any_cbc = false;
  for (uint32_t i = 0; i < out->cipher_count; ++i) {
    const bool a = is_aead(out->ciphers[i].encryption);
    any_aead |= a;
    any_cbc |= !a;
  }
  if (any_aead && any_cbc) [[unlikely]] {
    *why = "a proposal mixes AEAD and CBC ciphers";
    return false;
  }
  if (any_cbc) {
    for (uint32_t i = 0; i < integ_count; ++i) out->integrities[out->integrity_count++] = integ_tokens[i];
    if (out->integrity_count == 0) [[unlikely]] {
      *why = "a CBC proposal names no integrity algorithm";
      return false;
    }
  }
  // (ESP: the additional key exchanges of a rekey follow its main one, RFC 9370 2.2.4, so they need a group, PFS)
  if (kind == ProposalKind::Esp && out->addke.any() && out->group_count == 0) [[unlikely]] {
    *why = "an ESP proposal with additional key exchanges names no Diffie-Hellman group";
    return false;
  }
  if (kind == ProposalKind::Ike) {
    if (out->prf_count == 0) {
      for (uint32_t i = 0; i < implied_count; ++i) out->prfs[out->prf_count++] = implied_prfs[i];
      if (out->prf_count == 0) {
        out->prfs[0] = Prf::HmacSha256;
        out->prfs[1] = Prf::HmacSha384;
        out->prfs[2] = Prf::HmacSha512;
        out->prf_count = 3;
      }
    }
    if (out->group_count == 0) [[unlikely]] {
      *why = "an IKE proposal names no Diffie-Hellman group";
      return false;
    }
  }
  return true;
}

}  // namespace

bool parse_proposals(StringView text, ProposalKind kind, ProposalList* out, const char** why, bool ikev1) {
  *out = ProposalList();
  const char* ignored = nullptr;
  if (!why) why = &ignored;
  uint64_t start = 0;
  for (uint64_t i = 0; i <= text.size(); ++i) {
    const bool end = i == text.size();
    const char c = end ? ',' : text[i];
    if (c != ',' && c != ' ' && c != '\n' && c != '\t' && c != '\r') continue;
    StringView piece = text.substr(start, i - start).trimmed();
    start = i + 1;
    if (piece.ends_with('!')) piece = piece.without_suffix(1);
    if (piece.empty()) continue;
    if (out->count >= ProposalList::kMax) [[unlikely]] {
      *why = "too many proposals";
      return false;
    }
    if (!parse_one(piece, kind, ikev1, &out->items[out->count], why)) [[unlikely]] return false;
    ++out->count;
  }
  if (out->count == 0) [[unlikely]] {
    *why = "no proposal";
    return false;
  }
  return true;
}

bool AdditionalKeOffer::any() const {
  uint32_t total = 0;
  for (uint32_t c : counts) total |= c;
  return total != 0;
}
bool AdditionalKeOffer::all_optional() const {
  for (uint32_t i = 0; i < kMaxAdditionalKe; ++i)
    if (counts[i] && !allows(i, ikev2_id::kKeNone)) return false;
  return true;
}
bool AdditionalKeOffer::allows(uint32_t index, uint16_t method) const {
  if (index >= kMaxAdditionalKe) [[unlikely]] return false;
  if (counts[index] == 0) return method == ikev2_id::kKeNone;   // (not offered: as if NONE had been, RFC 9370 2.2.1)
  for (uint32_t k = 0; k < counts[index]; ++k)
    if (methods[index][k] == method) return true;
  return false;
}
bool Suite::has_addke() const {
  uint32_t any = 0;
  for (uint16_t m : addke) any |= m;
  return any != 0;
}

void default_ike_proposals(ProposalList* out) {
  const char* ignored = nullptr;
  (void)parse_proposals("aes256gcm16-aes128gcm16-chacha20poly1305-prfsha256-prfsha384-prfsha512-ecp256-ecp384-curve25519-modp2048,"
                        "aes256-aes128-sha256-sha384-sha512-sha1-ecp256-ecp384-curve25519-modp2048",
                        ProposalKind::Ike, out, &ignored);
}
void default_esp_proposals(ProposalList* out) {
  const char* ignored = nullptr;
  (void)parse_proposals("aes256gcm16-aes128gcm16-chacha20poly1305,aes256-aes128-sha256-sha1-sha384-sha512", ProposalKind::Esp, out, &ignored);
}
void default_ikev1_proposals(ProposalList* out) {
  const char* ignored = nullptr;
  (void)parse_proposals("aes256-aes128-3des-sha256-sha1-modp2048-modp1024", ProposalKind::Ike, out, &ignored, true);
}
void default_ikev1_esp_proposals(ProposalList* out) {
  const char* ignored = nullptr;
  (void)parse_proposals("aes256gcm16-aes128gcm16,aes256-aes128-3des-sha1-sha256", ProposalKind::Esp, out, &ignored, true);
}

// ---- PRF

namespace {
// HMAC over up to four pieces (RFC 2104), without joining them first.
void hmac_parts(crypto::HashKind kind, ConstByteView key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView d, uint8_t* out) {
  const uint32_t block = crypto::hash_block_size(kind), size = crypto::hash_size(kind);
  uint8_t k[crypto::kMaxHashBlock] = {};
  if (key.size() > block) crypto::hash(kind, key, k);
  else if (!key.empty()) ByteView(k).first(key.size()).copy_from(key);
  uint8_t pad[crypto::kMaxHashBlock];
  for (uint32_t i = 0; i < block; ++i) pad[i] = static_cast<uint8_t>(k[i] ^ 0x36);
  crypto::Hasher inner(kind);
  inner.update(ConstByteView(pad, block));
  inner.update(a);
  inner.update(b);
  inner.update(c);
  inner.update(d);
  uint8_t inner_digest[crypto::kMaxHashSize];
  inner.finish(inner_digest);
  for (uint32_t i = 0; i < block; ++i) pad[i] = static_cast<uint8_t>(k[i] ^ 0x5C);
  crypto::Hasher outer(kind);
  outer.update(ConstByteView(pad, block));
  outer.update(ConstByteView(inner_digest, size));
  outer.finish(out);
  wipe_bytes(ByteView(k));
  wipe_bytes(ByteView(pad));
  wipe_bytes(ByteView(inner_digest));
}
}  // namespace

void prf(Prf p, ConstByteView key, ConstByteView data, uint8_t* out) { hmac_parts(prf_hash(p), key, data, {}, {}, {}, out); }

void prf_parts(Prf p, ConstByteView key, ConstByteView a, ConstByteView b, ConstByteView c, ConstByteView d, uint8_t* out) {
  hmac_parts(prf_hash(p), key, a, b, c, d, out);
}

bool prf_plus(Prf p, ConstByteView key, ConstByteView seed, ByteView out) {
  const uint32_t size = prf_bytes(p);
  if (size == 0 || out.size() > uint64_t{255} * size) [[unlikely]] return false;
  uint8_t t[crypto::kMaxHashSize];
  uint32_t t_bytes = 0;
  uint64_t done = 0;
  for (uint32_t n = 1; done < out.size(); ++n) {
    const uint8_t counter = static_cast<uint8_t>(n);
    prf_parts(p, key, ConstByteView(t, t_bytes), seed, ConstByteView(&counter, 1), {}, t);
    t_bytes = size;
    const uint64_t take = out.size() - done < size ? out.size() - done : size;
    out.subview(done, take).copy_from(ConstByteView(t, take));
    done += take;
  }
  wipe_bytes(ByteView(t));
  return true;
}

// ---- Diffie-Hellman

namespace {

// RFC 2409 section 6.2 (the second Oakley group) and RFC 3526 section 3: the primes are 2^n - 2^(n-64) - 1 + 2^64 * floor(2^(n-130) pi +
// x); the generator is 2. (A host test checks that both are safe primes.)
constexpr uint8_t kModp1024[128] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE6, 0x53, 0x81,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr uint8_t kModp2048[256] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D,
    0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05, 0x98, 0xDA, 0x48, 0x36, 0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56, 0x20, 0x85, 0x52, 0xBB, 0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D,
    0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04, 0xF1, 0x74, 0x6C, 0x08, 0xCA, 0x18, 0x21, 0x7C, 0x32, 0x90, 0x5E, 0x46, 0x2E, 0x36, 0xCE, 0x3B,
    0xE3, 0x9E, 0x77, 0x2C, 0x18, 0x0E, 0x86, 0x03, 0x9B, 0x27, 0x83, 0xA2, 0xEC, 0x07, 0xA2, 0x8F, 0xB5, 0xC5, 0x5D, 0xF0, 0x6F, 0x4C, 0x52, 0xC9,
    0xDE, 0x2B, 0xCB, 0xF6, 0x95, 0x58, 0x17, 0x18, 0x39, 0x95, 0x49, 0x7C, 0xEA, 0x95, 0x6A, 0xE5, 0x15, 0xD2, 0x26, 0x18, 0x98, 0xFA, 0x05, 0x10,
    0x15, 0x72, 0x8E, 0x5A, 0x8A, 0xAC, 0xAA, 0x68, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// RFC 3526 sections 2, 4 and 5 (made from the same formula as the two above, and checked against them by a script).
constexpr uint8_t kModp1536[192] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D,
    0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05, 0x98, 0xDA, 0x48, 0x36, 0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56, 0x20, 0x85, 0x52, 0xBB, 0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D,
    0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04, 0xF1, 0x74, 0x6C, 0x08, 0xCA, 0x23, 0x73, 0x27, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr uint8_t kModp3072[384] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D,
    0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05, 0x98, 0xDA, 0x48, 0x36, 0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56, 0x20, 0x85, 0x52, 0xBB, 0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D,
    0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04, 0xF1, 0x74, 0x6C, 0x08, 0xCA, 0x18, 0x21, 0x7C, 0x32, 0x90, 0x5E, 0x46, 0x2E, 0x36, 0xCE, 0x3B,
    0xE3, 0x9E, 0x77, 0x2C, 0x18, 0x0E, 0x86, 0x03, 0x9B, 0x27, 0x83, 0xA2, 0xEC, 0x07, 0xA2, 0x8F, 0xB5, 0xC5, 0x5D, 0xF0, 0x6F, 0x4C, 0x52, 0xC9,
    0xDE, 0x2B, 0xCB, 0xF6, 0x95, 0x58, 0x17, 0x18, 0x39, 0x95, 0x49, 0x7C, 0xEA, 0x95, 0x6A, 0xE5, 0x15, 0xD2, 0x26, 0x18, 0x98, 0xFA, 0x05, 0x10,
    0x15, 0x72, 0x8E, 0x5A, 0x8A, 0xAA, 0xC4, 0x2D, 0xAD, 0x33, 0x17, 0x0D, 0x04, 0x50, 0x7A, 0x33, 0xA8, 0x55, 0x21, 0xAB, 0xDF, 0x1C, 0xBA, 0x64,
    0xEC, 0xFB, 0x85, 0x04, 0x58, 0xDB, 0xEF, 0x0A, 0x8A, 0xEA, 0x71, 0x57, 0x5D, 0x06, 0x0C, 0x7D, 0xB3, 0x97, 0x0F, 0x85, 0xA6, 0xE1, 0xE4, 0xC7,
    0xAB, 0xF5, 0xAE, 0x8C, 0xDB, 0x09, 0x33, 0xD7, 0x1E, 0x8C, 0x94, 0xE0, 0x4A, 0x25, 0x61, 0x9D, 0xCE, 0xE3, 0xD2, 0x26, 0x1A, 0xD2, 0xEE, 0x6B,
    0xF1, 0x2F, 0xFA, 0x06, 0xD9, 0x8A, 0x08, 0x64, 0xD8, 0x76, 0x02, 0x73, 0x3E, 0xC8, 0x6A, 0x64, 0x52, 0x1F, 0x2B, 0x18, 0x17, 0x7B, 0x20, 0x0C,
    0xBB, 0xE1, 0x17, 0x57, 0x7A, 0x61, 0x5D, 0x6C, 0x77, 0x09, 0x88, 0xC0, 0xBA, 0xD9, 0x46, 0xE2, 0x08, 0xE2, 0x4F, 0xA0, 0x74, 0xE5, 0xAB, 0x31,
    0x43, 0xDB, 0x5B, 0xFC, 0xE0, 0xFD, 0x10, 0x8E, 0x4B, 0x82, 0xD1, 0x20, 0xA9, 0x3A, 0xD2, 0xCA, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr uint8_t kModp4096[512] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34, 0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1,
    0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74, 0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37, 0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45,
    0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6, 0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6, 0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D,
    0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05, 0x98, 0xDA, 0x48, 0x36, 0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56, 0x20, 0x85, 0x52, 0xBB, 0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D,
    0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04, 0xF1, 0x74, 0x6C, 0x08, 0xCA, 0x18, 0x21, 0x7C, 0x32, 0x90, 0x5E, 0x46, 0x2E, 0x36, 0xCE, 0x3B,
    0xE3, 0x9E, 0x77, 0x2C, 0x18, 0x0E, 0x86, 0x03, 0x9B, 0x27, 0x83, 0xA2, 0xEC, 0x07, 0xA2, 0x8F, 0xB5, 0xC5, 0x5D, 0xF0, 0x6F, 0x4C, 0x52, 0xC9,
    0xDE, 0x2B, 0xCB, 0xF6, 0x95, 0x58, 0x17, 0x18, 0x39, 0x95, 0x49, 0x7C, 0xEA, 0x95, 0x6A, 0xE5, 0x15, 0xD2, 0x26, 0x18, 0x98, 0xFA, 0x05, 0x10,
    0x15, 0x72, 0x8E, 0x5A, 0x8A, 0xAA, 0xC4, 0x2D, 0xAD, 0x33, 0x17, 0x0D, 0x04, 0x50, 0x7A, 0x33, 0xA8, 0x55, 0x21, 0xAB, 0xDF, 0x1C, 0xBA, 0x64,
    0xEC, 0xFB, 0x85, 0x04, 0x58, 0xDB, 0xEF, 0x0A, 0x8A, 0xEA, 0x71, 0x57, 0x5D, 0x06, 0x0C, 0x7D, 0xB3, 0x97, 0x0F, 0x85, 0xA6, 0xE1, 0xE4, 0xC7,
    0xAB, 0xF5, 0xAE, 0x8C, 0xDB, 0x09, 0x33, 0xD7, 0x1E, 0x8C, 0x94, 0xE0, 0x4A, 0x25, 0x61, 0x9D, 0xCE, 0xE3, 0xD2, 0x26, 0x1A, 0xD2, 0xEE, 0x6B,
    0xF1, 0x2F, 0xFA, 0x06, 0xD9, 0x8A, 0x08, 0x64, 0xD8, 0x76, 0x02, 0x73, 0x3E, 0xC8, 0x6A, 0x64, 0x52, 0x1F, 0x2B, 0x18, 0x17, 0x7B, 0x20, 0x0C,
    0xBB, 0xE1, 0x17, 0x57, 0x7A, 0x61, 0x5D, 0x6C, 0x77, 0x09, 0x88, 0xC0, 0xBA, 0xD9, 0x46, 0xE2, 0x08, 0xE2, 0x4F, 0xA0, 0x74, 0xE5, 0xAB, 0x31,
    0x43, 0xDB, 0x5B, 0xFC, 0xE0, 0xFD, 0x10, 0x8E, 0x4B, 0x82, 0xD1, 0x20, 0xA9, 0x21, 0x08, 0x01, 0x1A, 0x72, 0x3C, 0x12, 0xA7, 0x87, 0xE6, 0xD7,
    0x88, 0x71, 0x9A, 0x10, 0xBD, 0xBA, 0x5B, 0x26, 0x99, 0xC3, 0x27, 0x18, 0x6A, 0xF4, 0xE2, 0x3C, 0x1A, 0x94, 0x68, 0x34, 0xB6, 0x15, 0x0B, 0xDA,
    0x25, 0x83, 0xE9, 0xCA, 0x2A, 0xD4, 0x4C, 0xE8, 0xDB, 0xBB, 0xC2, 0xDB, 0x04, 0xDE, 0x8E, 0xF9, 0x2E, 0x8E, 0xFC, 0x14, 0x1F, 0xBE, 0xCA, 0xA6,
    0x28, 0x7C, 0x59, 0x47, 0x4E, 0x6B, 0xC0, 0x5D, 0x99, 0xB2, 0x96, 0x4F, 0xA0, 0x90, 0xC3, 0xA2, 0x23, 0x3B, 0xA1, 0x86, 0x51, 0x5B, 0xE7, 0xED,
    0x1F, 0x61, 0x29, 0x70, 0xCE, 0xE2, 0xD7, 0xAF, 0xB8, 0x1B, 0xDD, 0x76, 0x21, 0x70, 0x48, 0x1C, 0xD0, 0x06, 0x91, 0x27, 0xD5, 0xB0, 0x5A, 0xA9,
    0x93, 0xB4, 0xEA, 0x98, 0x8D, 0x8F, 0xDD, 0xC1, 0x86, 0xFF, 0xB7, 0xDC, 0x90, 0xA6, 0xC0, 0x8F, 0x4D, 0xF4, 0x35, 0xC9, 0x34, 0x06, 0x31, 0x99,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

ConstByteView modp_prime(DhGroup g) {
  switch (g) {
    case DhGroup::Modp1024: return ConstByteView(kModp1024);
    case DhGroup::Modp1536: return ConstByteView(kModp1536);
    case DhGroup::Modp3072: return ConstByteView(kModp3072);
    case DhGroup::Modp4096: return ConstByteView(kModp4096);
    default: return ConstByteView(kModp2048);
  }
}
bool is_modp(DhGroup g) {
  return g == DhGroup::Modp1024 || g == DhGroup::Modp1536 || g == DhGroup::Modp2048 || g == DhGroup::Modp3072 || g == DhGroup::Modp4096;
}
crypto::EcCurve ec_curve(DhGroup g) {
  return g == DhGroup::Ecp521 ? crypto::EcCurve::P521 : g == DhGroup::Ecp384 ? crypto::EcCurve::P384 : crypto::EcCurve::P256;
}
bool is_ecp(DhGroup g) { return g == DhGroup::Ecp256 || g == DhGroup::Ecp384 || g == DhGroup::Ecp521; }

// base^exponent mod p into `out` (the prime's length, big-endian). The exponent is secret: a ladder over all of its bits.
bool modp_power(DhGroup g, ConstByteView base, ConstByteView exponent, ByteView out) {
  crypto::MontRsa mont;
  if (!mont.init(modp_prime(g))) [[unlikely]] return false;
  crypto::MontRsa::Num b, bm, r, plain;
  if (!mont.load(base, &b)) [[unlikely]] return false;
  mont.to_mont(b, &bm);
  mont.pow_secret(bm, exponent, &r);
  mont.from_mont(r, &plain);
  const bool stored = mont.store(plain, out);
  wipe_bytes(bytes_of(r));
  wipe_bytes(bytes_of(plain));
  return stored;
}

}  // namespace

void DhKey::wipe() {
  wipe_bytes(ByteView(private_));
  private_bytes_ = 0;
}

bool DhKey::generate(DhGroup group, crypto::IRandom& random) {
  wipe();
  group_ = group;
  public_bytes_ = dh_public_bytes(group);
  if (is_modp(group)) {
    // A 256-bit exponent: twice the 112..128 bits of security these groups give (RFC 3526 section 8); 384 bits for MODP-3072 and
    // MODP-4096, inside RFC 3526's 260..380-bit range for them.
    private_bytes_ = group == DhGroup::Modp3072 || group == DhGroup::Modp4096 ? 48 : 32;
    if (!random.fill(ByteView(private_).first(private_bytes_))) [[unlikely]] return false;
    private_[0] |= 0x80;   // (a full-length exponent: never a tiny one)
    const uint8_t generator = 2;
    return modp_power(group, ConstByteView(&generator, 1), ConstByteView(private_, private_bytes_), ByteView(public_).first(public_bytes_));
  }
  if (is_ecp(group)) {
    const crypto::EcCurve curve = ec_curve(group);
    private_bytes_ = crypto::ec_field_size(curve);
    uint8_t point[crypto::kMaxEcPoint];
    if (!crypto::ec_generate_private(curve, random, private_) || !crypto::ec_public_key(curve, private_, point)) [[unlikely]] return false;
    ByteView(public_).first(public_bytes_).copy_from(ConstByteView(point + 1, public_bytes_));
    return true;
  }
  if (group == DhGroup::Curve25519) {
    private_bytes_ = 32;
    if (!random.fill(ByteView(private_).first(32))) [[unlikely]] return false;
    crypto::x25519_public_key(private_, public_);
    return true;
  }
  group_ = DhGroup::None;
  public_bytes_ = 0;
  return false;
}

bool DhKey::shared_secret(ConstByteView peer, ByteView out) const {
  if (group_ == DhGroup::None || peer.size() != public_bytes_ || out.size() != dh_shared_bytes(group_)) [[unlikely]] return false;
  if (is_modp(group_)) {
    // 1 < y < p - 1 (RFC 6989 2.1): y is below p, not 0 or 1, and not p - 1 (p ends in 0xFF, so p - 1 is p with its last byte 0xFE).
    const ConstByteView p = modp_prime(group_);
    bool below = false, decided = false;
    for (uint64_t i = 0; i < p.size() && !decided; ++i)
      if (peer[i] != p[i]) {
        below = peer[i] < p[i];
        decided = true;
      }
    uint32_t high = 0;
    for (uint64_t i = 0; i + 1 < peer.size(); ++i) high |= peer[i];
    const uint8_t last = peer[peer.size() - 1];
    bool p_minus_one = true;
    for (uint64_t i = 0; i + 1 < p.size(); ++i) p_minus_one &= peer[i] == p[i];
    p_minus_one &= last == 0xFE;
    if (!below || (high == 0 && last <= 1) || p_minus_one) [[unlikely]] return false;
    return modp_power(group_, peer, ConstByteView(private_, private_bytes_), out);
  }
  if (is_ecp(group_)) {
    uint8_t point[crypto::kMaxEcPoint];
    point[0] = 0x04;
    ByteView(point).subview(1, peer.size()).copy_from(peer);
    return crypto::ec_ecdh(ec_curve(group_), private_, ConstByteView(point, 1 + peer.size()), out.data());
  }
  return crypto::x25519_shared_secret(private_, peer.data(), out.data());
}

// ---- key exchange methods (RFC 9370 additional key exchanges)

namespace {

// The ML-KEM parameter set of a transform type 4 ID; false for anything else.
bool mlkem_set(uint16_t method, crypto::MlKemParameterSet* out) {
  if (method == ikev2_id::kKeMlKem512) *out = crypto::MlKemParameterSet::MlKem512;
  else if (method == ikev2_id::kKeMlKem768) *out = crypto::MlKemParameterSet::MlKem768;
  else if (method == ikev2_id::kKeMlKem1024) *out = crypto::MlKemParameterSet::MlKem1024;
  else return false;
  return true;
}

}  // namespace

bool ke_is_mlkem(uint16_t method) {
  crypto::MlKemParameterSet set;
  return mlkem_set(method, &set);
}
bool ke_method_known(uint16_t method) { return ke_is_mlkem(method) || dh_group_known(static_cast<DhGroup>(method)); }
const char* ke_method_name(uint16_t method) { return dh_name(static_cast<DhGroup>(method)); }

void KeyExchange::wipe() {
  dh_.wipe();
  wipe_bytes(ByteView(decapsulation_key_));
  method_ = 0;
  responder_ = false;
}

bool KeyExchange::respond(uint16_t method, crypto::IRandom& random, ConstByteView peer, ByteView out) {
  wipe();
  crypto::MlKemParameterSet set;
  if (mlkem_set(method, &set)) {
    // (mlkem_encaps checks the encapsulation key first: its length and FIPS 203 7.2's modulus check)
    if (out.size() < crypto::kMlKemSharedSecretSize ||
        !crypto::mlkem_encaps(set, random, peer, out.first(crypto::kMlKemSharedSecretSize),
                              ByteView(encapsulation_key_).first(crypto::mlkem_ciphertext_size(set)))) [[unlikely]] {
      wipe_bytes(out);
      wipe();
      return false;
    }
    method_ = method;
    responder_ = true;
    return true;
  }
  const DhGroup g = static_cast<DhGroup>(method);
  const uint32_t n = dh_shared_bytes(g);
  if (!dh_group_known(g) || out.size() < n || !dh_.generate(g, random) || !dh_.shared_secret(peer, out.first(n))) [[unlikely]] {
    wipe_bytes(out);
    wipe();
    return false;
  }
  method_ = method;
  responder_ = true;
  return true;
}

bool KeyExchange::generate(uint16_t method, crypto::IRandom& random) {
  wipe();
  crypto::MlKemParameterSet set;
  if (mlkem_set(method, &set)) {
    if (!crypto::mlkem_keygen(set, random, ByteView(encapsulation_key_).first(crypto::mlkem_encapsulation_key_size(set)),
                              ByteView(decapsulation_key_).first(crypto::mlkem_decapsulation_key_size(set)))) [[unlikely]] {
      wipe();
      return false;
    }
    method_ = method;
    return true;
  }
  if (!dh_group_known(static_cast<DhGroup>(method)) || !dh_.generate(static_cast<DhGroup>(method), random)) [[unlikely]] {
    wipe();
    return false;
  }
  method_ = method;
  return true;
}

ConstByteView KeyExchange::public_value() const {
  crypto::MlKemParameterSet set;
  if (mlkem_set(method_, &set))
    return ConstByteView(encapsulation_key_).first(responder_ ? crypto::mlkem_ciphertext_size(set) : crypto::mlkem_encapsulation_key_size(set));
  return method_ ? dh_.public_value() : ConstByteView();
}

uint32_t KeyExchange::peer_bytes() const {
  crypto::MlKemParameterSet set;
  if (mlkem_set(method_, &set)) return responder_ ? crypto::mlkem_encapsulation_key_size(set) : crypto::mlkem_ciphertext_size(set);
  return method_ ? dh_public_bytes(static_cast<DhGroup>(method_)) : 0;
}

uint32_t KeyExchange::shared_bytes() const {
  if (ke_is_mlkem(method_)) return crypto::kMlKemSharedSecretSize;
  return method_ ? dh_shared_bytes(static_cast<DhGroup>(method_)) : 0;
}

bool KeyExchange::complete(ConstByteView peer, ByteView out) const {
  const uint32_t n = shared_bytes();
  if (n == 0 || responder_ || out.size() < n || peer.size() != peer_bytes()) [[unlikely]] return false;
  crypto::MlKemParameterSet set;
  if (mlkem_set(method_, &set))
    return crypto::mlkem_decaps(set, ConstByteView(decapsulation_key_).first(crypto::mlkem_decapsulation_key_size(set)), peer, out.first(n));
  return dh_.shared_secret(peer, out.first(n));
}

// ---- ciphers

void Cipher::wipe() {
  wipe_bytes(bytes_of(aes_));
  wipe_bytes(bytes_of(gcm_));
  wipe_bytes(bytes_of(chacha_));
  wipe_bytes(bytes_of(des3_));
  wipe_bytes(ByteView(salt_));
  encryption_ = Encryption::None;
}

bool Cipher::set_key(Encryption e, uint16_t key_bits, ConstByteView key) {
  wipe();
  if (key.size() != encryption_key_bytes(e, key_bits) || key.empty()) [[unlikely]] return false;
  bool ok = false;
  switch (e) {
    case Encryption::AesCbc: ok = (key_bits == 128 || key_bits == 192 || key_bits == 256) && aes_.set_key(key); break;
    case Encryption::TripleDesCbc: ok = des3_.set_key(key); break;
    case Encryption::AesGcm16:
    case Encryption::AesGcm12:
    case Encryption::AesGcm8:
      ok = (key_bits == 128 || key_bits == 192 || key_bits == 256) && gcm_.set_key(key.first(key.size() - 4));
      ByteView(salt_).copy_from(key.last(4));
      break;
    case Encryption::ChaCha20Poly1305:
      ok = chacha_.set_key(key.first(32));
      ByteView(salt_).copy_from(key.last(4));
      break;
    case Encryption::None: break;
  }
  if (!ok) [[unlikely]] {
    wipe();
    return false;
  }
  encryption_ = e;
  return true;
}

uint32_t Cipher::iv_bytes() const { return encryption_ == Encryption::TripleDesCbc ? 8 : encryption_ == Encryption::AesCbc ? 16 : 8; }
uint32_t Cipher::block_bytes() const { return encryption_ == Encryption::TripleDesCbc ? 8 : encryption_ == Encryption::AesCbc ? 16 : 1; }

void Cipher::cbc(const uint8_t* iv, ByteView data, bool decrypt) const {
  if (encryption_ == Encryption::AesCbc) {
    aes_.cbc(iv, data, decrypt);
    return;
  }
  if (encryption_ != Encryption::TripleDesCbc) return;
  uint8_t chain[8];
  ByteView(chain).copy_from(ConstByteView(iv, 8));
  for (uint64_t at = 0; at + 8 <= data.size(); at += 8) {
    uint8_t* block = data.subview(at, 8).data();
    if (decrypt) {
      uint8_t saved[8] = {}, plain[8];
      ByteView(saved).copy_from(ConstByteView(block, 8));
      des3_.decrypt_block(block, plain);
      for (int i = 0; i < 8; ++i) block[i] = static_cast<uint8_t>(plain[i] ^ chain[i]);
      ByteView(chain).copy_from(ConstByteView(saved));
    } else {
      for (int i = 0; i < 8; ++i) block[i] ^= chain[i];
      uint8_t cipher[8];
      des3_.encrypt_block(block, cipher);
      ByteView(block, 8).copy_from(ConstByteView(cipher));
      ByteView(chain).copy_from(ConstByteView(cipher));
    }
  }
}

void Cipher::nonce(const uint8_t iv[8], uint8_t out[12]) const {
  ByteView(out, 12).first(4).copy_from(ConstByteView(salt_));
  ByteView(out, 12).subview(4, 8).copy_from(ConstByteView(iv, 8));
}

void Cipher::seal(const uint8_t iv[8], ConstByteView aad, ByteView data, ByteView tag) const {
  const uint32_t icv = icv_bytes();
  if (icv == 0 || tag.size() != icv) [[unlikely]] return;
  uint8_t n[12], full[16];
  nonce(iv, n);
  if (is_aes_gcm(encryption_)) gcm_.seal(n, aad, data, full);
  else chacha_.seal(n, aad, data, full);
  tag.copy_from(ConstByteView(full, icv));
}

bool Cipher::open(const uint8_t iv[8], ConstByteView aad, ByteView data, ConstByteView tag) const {
  const uint32_t icv = icv_bytes();
  if (icv == 0 || tag.size() != icv) [[unlikely]] return false;
  uint8_t n[12];
  nonce(iv, n);
  if (encryption_ == Encryption::ChaCha20Poly1305) return chacha_.open(n, aad, data, tag.data());
  if (icv == 16) return gcm_.open(n, aad, data, tag.data());
  // A truncated tag (RFC 4106 6): the full tag of the AAD and ciphertext, compared in its first `icv` bytes, then the decryption.
  uint8_t y[16] = {}, expected[16];
  gcm_.ghash(y, aad);
  gcm_.ghash(y, ConstByteView(data));
  gcm_.finish(n, y, aad.size(), data.size(), expected);
  if (!crypto::equal_constant_time(expected, tag.data(), icv)) [[unlikely]] return false;
  gcm_.ctr_at(n, 0, data);
  return true;
}

// ---- integrity

void Mac::wipe() {
  wipe_bytes(ByteView(key_));
  key_bytes_ = 0;
  kind_ = Integrity::None;
}

bool Mac::set_key(Integrity i, ConstByteView key) {
  wipe();
  if (i == Integrity::None || key.size() != integrity_key_bytes(i)) [[unlikely]] return false;
  kind_ = i;
  key_bytes_ = static_cast<uint32_t>(key.size());
  ByteView(key_).first(key_bytes_).copy_from(key);
  return true;
}

void Mac::compute(ConstByteView a, ConstByteView b, uint8_t* out) const {
  uint8_t full[crypto::kMaxHashSize];
  hmac_parts(integrity_hash(kind_), ConstByteView(key_, key_bytes_), a, b, {}, {}, full);
  ByteView(out, icv_bytes()).copy_from(ConstByteView(full, icv_bytes()));
  wipe_bytes(ByteView(full));
}

bool Mac::verify(ConstByteView a, ConstByteView b, ConstByteView icv) const {
  if (kind_ == Integrity::None || icv.size() != icv_bytes()) [[unlikely]] return false;
  uint8_t expected[32];
  compute(a, b, expected);
  return crypto::equal_constant_time(expected, icv.data(), icv_bytes());
}

}  // namespace network::vpn::ipsec
