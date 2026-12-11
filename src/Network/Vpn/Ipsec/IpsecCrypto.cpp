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
#include "Crypto/Ffdh.hpp"
#include "Crypto/X448.hpp"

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
         g == DhGroup::Ecp256 || g == DhGroup::Ecp384 || g == DhGroup::Ecp521 || g == DhGroup::Curve25519 || g == DhGroup::Curve448;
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
    case DhGroup::Curve448: return 56;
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
    case DhGroup::Curve448: return 56;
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
    case DhGroup::Curve448: return "Curve448";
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
                                  {"x25519", DhGroup::Curve25519}, {"curve448", DhGroup::Curve448}, {"x448", DhGroup::Curve448}};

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

// The shared MODP groups of Crypto/Ffdh.hpp (RFC 2409 6.2, RFC 3526).
crypto::FfdhGroup modp_group(DhGroup g) {
  switch (g) {
    case DhGroup::Modp1024: return crypto::FfdhGroup::Modp1024;
    case DhGroup::Modp1536: return crypto::FfdhGroup::Modp1536;
    case DhGroup::Modp3072: return crypto::FfdhGroup::Modp3072;
    case DhGroup::Modp4096: return crypto::FfdhGroup::Modp4096;
    default: return crypto::FfdhGroup::Modp2048;
  }
}
bool is_modp(DhGroup g) {
  return g == DhGroup::Modp1024 || g == DhGroup::Modp1536 || g == DhGroup::Modp2048 || g == DhGroup::Modp3072 || g == DhGroup::Modp4096;
}
crypto::EcCurve ec_curve(DhGroup g) {
  return g == DhGroup::Ecp521 ? crypto::EcCurve::P521 : g == DhGroup::Ecp384 ? crypto::EcCurve::P384 : crypto::EcCurve::P256;
}
bool is_ecp(DhGroup g) { return g == DhGroup::Ecp256 || g == DhGroup::Ecp384 || g == DhGroup::Ecp521; }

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
    // MODP-4096, inside RFC 3526's 260..380-bit range for them (crypto::ffdh_exponent_bytes).
    private_bytes_ = crypto::ffdh_exponent_bytes(modp_group(group));
    if (!random.fill(ByteView(private_).first(private_bytes_))) [[unlikely]] return false;
    private_[0] |= 0x80;   // (a full-length exponent: never a tiny one)
    const uint8_t generator = 2;
    crypto::FfdhWork work;
    return crypto::ffdh_power(work, modp_group(group), ConstByteView(&generator, 1), ConstByteView(private_, private_bytes_), ByteView(public_).first(public_bytes_));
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
  if (group == DhGroup::Curve448) {   // (RFC 8031: the private key is 56 random bytes, the KE data X448(k, 5))
    private_bytes_ = crypto::kX448Bytes;
    if (!random.fill(ByteView(private_).first(crypto::kX448Bytes))) [[unlikely]] return false;
    crypto::x448_public_key(private_, public_);
    return true;
  }
  group_ = DhGroup::None;
  public_bytes_ = 0;
  return false;
}

bool DhKey::shared_secret(ConstByteView peer, ByteView out) const {
  if (group_ == DhGroup::None || peer.size() != public_bytes_ || out.size() != dh_shared_bytes(group_)) [[unlikely]] return false;
  if (is_modp(group_)) {
    // 1 < y < p - 1 (RFC 6989 2.1); the secret is the prime's length, left padded (RFC 7296 2.14)
    if (!crypto::ffdh_public_valid(modp_group(group_), peer)) [[unlikely]] return false;
    crypto::FfdhWork work;
    return crypto::ffdh_power(work, modp_group(group_), peer, ConstByteView(private_, private_bytes_), out);
  }
  if (is_ecp(group_)) {
    uint8_t point[crypto::kMaxEcPoint];
    point[0] = 0x04;
    ByteView(point).subview(1, peer.size()).copy_from(peer);
    return crypto::ec_ecdh(ec_curve(group_), private_, ConstByteView(point, 1 + peer.size()), out.data());
  }
  // RFC 8031 section 2.2: an all-zero result (a peer value of small order) is refused
  if (group_ == DhGroup::Curve448) return crypto::x448_shared_secret(private_, peer.data(), out.data());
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
