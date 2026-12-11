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

#include "Network/Vpn/OpenVpn/OpenVpnTlsOptions.hpp"

namespace network::vpn::openvpn {

namespace {

// The algorithm bits of OpenSSL's ssl_cipher_st, for the suites this TLS has (ssl_local.h: SSL_kECDHE, SSL_aRSA, ...).
constexpr uint32_t kECDHE = 1u << 0, kRSA = 1u << 1, kOther = 1u << 7;                      // key exchange (kOther: none of these)
constexpr uint32_t aRSA = 1u << 0, aECDSA = 1u << 1, aNULL = 1u << 2;                        // authentication
constexpr uint32_t eAES128 = 1u << 0, eAES256 = 1u << 1, eAES128GCM = 1u << 2, eAES256GCM = 1u << 3, eCHACHA20 = 1u << 4,
                   eNULL = 1u << 5;                                                          // encryption
constexpr uint32_t mSHA1 = 1u << 0, mSHA256 = 1u << 1, mSHA384 = 1u << 2, mAEAD = 1u << 3;   // MAC
constexpr uint32_t sHIGH = 1u << 0, sFIPS = 1u << 1, sNOT_DEFAULT = 1u << 2;                 // strength classes
constexpr uint16_t kTls1 = 0x0301, kTls12 = 0x0303;

struct Suite {
  uint16_t id;
  const char* openssl;   // OpenSSL's name
  const char* iana;      // the IANA (standard) name; OpenVPN's translation table writes it with dashes
  uint32_t mkey, auth, enc, mac, strength;
  uint16_t min_tls;
  uint16_t bits;         // strength_bits
};

// In OpenSSL's own order (ssl_create_cipher_list's arrangement: ECDHE, AES-GCM and ChaCha20 first, by strength, TLS 1.2 and AEAD bumped,
// as "openssl ciphers -v ALL" lists them).
constexpr Suite kSuites[] = {
    {0xc02c, "ECDHE-ECDSA-AES256-GCM-SHA384", "TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384", kECDHE, aECDSA, eAES256GCM, mAEAD, sHIGH | sFIPS, kTls12, 256},
    {0xc030, "ECDHE-RSA-AES256-GCM-SHA384", "TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384", kECDHE, aRSA, eAES256GCM, mAEAD, sHIGH | sFIPS, kTls12, 256},
    {0xcca9, "ECDHE-ECDSA-CHACHA20-POLY1305", "TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256", kECDHE, aECDSA, eCHACHA20, mAEAD, sHIGH, kTls12, 256},
    {0xcca8, "ECDHE-RSA-CHACHA20-POLY1305", "TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256", kECDHE, aRSA, eCHACHA20, mAEAD, sHIGH, kTls12, 256},
    {0xc02b, "ECDHE-ECDSA-AES128-GCM-SHA256", "TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256", kECDHE, aECDSA, eAES128GCM, mAEAD, sHIGH | sFIPS, kTls12, 128},
    {0xc02f, "ECDHE-RSA-AES128-GCM-SHA256", "TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256", kECDHE, aRSA, eAES128GCM, mAEAD, sHIGH | sFIPS, kTls12, 128},
    {0xc024, "ECDHE-ECDSA-AES256-SHA384", "TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384", kECDHE, aECDSA, eAES256, mSHA384, sHIGH | sFIPS, kTls12, 256},
    {0xc028, "ECDHE-RSA-AES256-SHA384", "TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384", kECDHE, aRSA, eAES256, mSHA384, sHIGH | sFIPS, kTls12, 256},
    {0xc023, "ECDHE-ECDSA-AES128-SHA256", "TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256", kECDHE, aECDSA, eAES128, mSHA256, sHIGH | sFIPS, kTls12, 128},
    {0xc027, "ECDHE-RSA-AES128-SHA256", "TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256", kECDHE, aRSA, eAES128, mSHA256, sHIGH | sFIPS, kTls12, 128},
    {0xc00a, "ECDHE-ECDSA-AES256-SHA", "TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA", kECDHE, aECDSA, eAES256, mSHA1, sHIGH | sFIPS, kTls1, 256},
    {0xc014, "ECDHE-RSA-AES256-SHA", "TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA", kECDHE, aRSA, eAES256, mSHA1, sHIGH | sFIPS, kTls1, 256},
    {0xc009, "ECDHE-ECDSA-AES128-SHA", "TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA", kECDHE, aECDSA, eAES128, mSHA1, sHIGH | sFIPS, kTls1, 128},
    {0xc013, "ECDHE-RSA-AES128-SHA", "TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA", kECDHE, aRSA, eAES128, mSHA1, sHIGH | sFIPS, kTls1, 128},
};
constexpr uint32_t kSuiteCount = sizeof kSuites / sizeof kSuites[0];
static_assert(kSuiteCount <= kMaxTlsSuites);

// OpenSSL's cipher_aliases that can match one of the suites above (the others match none of them, which is what a word OpenSSL does not
// know does too).
struct Alias {
  const char* name;
  uint32_t mkey, auth, enc, mac, strength;
  uint16_t min_tls;
};
constexpr uint32_t kAllEnc = ~eNULL;
constexpr Alias kAliases[] = {
    {"ALL", 0, 0, kAllEnc, 0, 0, 0},
    {"COMPLEMENTOFALL", 0, 0, eNULL, 0, 0, 0},
    {"COMPLEMENTOFDEFAULT", 0, 0, 0, 0, sNOT_DEFAULT, 0},
    {"kECDHE", kECDHE, 0, 0, 0, 0, 0},
    {"kEECDH", kECDHE, 0, 0, 0, 0, 0},
    {"ECDH", kECDHE, 0, 0, 0, 0, 0},
    {"ECDHE", kECDHE, ~aNULL, 0, 0, 0, 0},
    {"EECDH", kECDHE, ~aNULL, 0, 0, 0, 0},
    {"AECDH", kECDHE, aNULL, 0, 0, 0, 0},
    {"kRSA", kRSA, 0, 0, 0, 0, 0},
    {"RSA", kRSA, aRSA, 0, 0, 0, 0},
    {"aRSA", 0, aRSA, 0, 0, 0, 0},
    {"aECDSA", 0, aECDSA, 0, 0, 0, 0},
    {"ECDSA", 0, aECDSA, 0, 0, 0, 0},
    {"aNULL", 0, aNULL, 0, 0, 0, 0},
    {"eNULL", 0, 0, eNULL, 0, 0, 0},
    {"NULL", 0, 0, eNULL, 0, 0, 0},
    {"AES128", 0, 0, eAES128 | eAES128GCM, 0, 0, 0},
    {"AES256", 0, 0, eAES256 | eAES256GCM, 0, 0, 0},
    {"AES", 0, 0, eAES128 | eAES256 | eAES128GCM | eAES256GCM, 0, 0, 0},
    {"AESGCM", 0, 0, eAES128GCM | eAES256GCM, 0, 0, 0},
    {"CHACHA20", 0, 0, eCHACHA20, 0, 0, 0},
    {"CBC", 0, 0, eAES128 | eAES256, 0, 0, 0},
    {"SHA1", 0, 0, 0, mSHA1, 0, 0},
    {"SHA", 0, 0, 0, mSHA1, 0, 0},
    {"SHA256", 0, 0, 0, mSHA256, 0, 0},
    {"SHA384", 0, 0, 0, mSHA384, 0, 0},
    {"TLSv1", 0, 0, 0, 0, 0, kTls1},
    {"TLSv1.0", 0, 0, 0, 0, 0, kTls1},
    {"TLSv1.2", 0, 0, 0, 0, 0, kTls12},
    {"HIGH", 0, 0, 0, 0, sHIGH, 0},
    {"FIPS", 0, 0, 0, 0, sFIPS, 0},
    // aliases OpenSSL has for what this TLS does not (they match none of the suites above, but are words OpenSSL reads on after '+')
    {"kDHr", kOther, 0, 0, 0, 0, 0}, {"kDHd", kOther, 0, 0, 0, 0, 0}, {"kDH", kOther, 0, 0, 0, 0, 0}, {"kEDH", kOther, 0, 0, 0, 0, 0},
    {"kDHE", kOther, 0, 0, 0, 0, 0}, {"DH", kOther, 0, 0, 0, 0, 0}, {"kECDHr", kOther, 0, 0, 0, 0, 0}, {"kECDHe", kOther, 0, 0, 0, 0, 0},
    {"kPSK", kOther, 0, 0, 0, 0, 0}, {"kRSAPSK", kOther, 0, 0, 0, 0, 0}, {"kECDHEPSK", kOther, 0, 0, 0, 0, 0}, {"kDHEPSK", kOther, 0, 0, 0, 0, 0},
    {"kSRP", kOther, 0, 0, 0, 0, 0}, {"kGOST", kOther, 0, 0, 0, 0, 0}, {"kGOST18", kOther, 0, 0, 0, 0, 0}, {"aDSS", kOther, 0, 0, 0, 0, 0},
    {"DSS", kOther, 0, 0, 0, 0, 0}, {"aECDH", kOther, 0, 0, 0, 0, 0}, {"aPSK", kOther, 0, 0, 0, 0, 0}, {"aGOST01", kOther, 0, 0, 0, 0, 0},
    {"aGOST12", kOther, 0, 0, 0, 0, 0}, {"aGOST", kOther, 0, 0, 0, 0, 0}, {"aSRP", kOther, 0, 0, 0, 0, 0}, {"EDH", kOther, 0, 0, 0, 0, 0},
    {"DHE", kOther, 0, 0, 0, 0, 0}, {"ADH", kOther, 0, 0, 0, 0, 0}, {"PSK", kOther, 0, 0, 0, 0, 0}, {"SRP", kOther, 0, 0, 0, 0, 0},
    {"3DES", kOther, 0, 0, 0, 0, 0}, {"RC4", kOther, 0, 0, 0, 0, 0}, {"RC2", kOther, 0, 0, 0, 0, 0}, {"IDEA", kOther, 0, 0, 0, 0, 0},
    {"SEED", kOther, 0, 0, 0, 0, 0}, {"GOST", kOther, 0, 0, 0, 0, 0}, {"GOST89", kOther, 0, 0, 0, 0, 0}, {"AESCCM", kOther, 0, 0, 0, 0, 0},
    {"AESCCM8", kOther, 0, 0, 0, 0, 0}, {"CAMELLIA128", kOther, 0, 0, 0, 0, 0}, {"CAMELLIA256", kOther, 0, 0, 0, 0, 0},
    {"CAMELLIA", kOther, 0, 0, 0, 0, 0}, {"ARIA", kOther, 0, 0, 0, 0, 0}, {"ARIAGCM", kOther, 0, 0, 0, 0, 0}, {"ARIA128", kOther, 0, 0, 0, 0, 0},
    {"ARIA256", kOther, 0, 0, 0, 0, 0}, {"MD5", kOther, 0, 0, 0, 0, 0}, {"GOST94", kOther, 0, 0, 0, 0, 0}, {"GOST89MAC", kOther, 0, 0, 0, 0, 0},
    {"GOST12", kOther, 0, 0, 0, 0, 0}, {"SSLv3", kOther, 0, 0, 0, 0, 0}, {"LOW", kOther, 0, 0, 0, 0, 0}, {"MEDIUM", kOther, 0, 0, 0, 0, 0},
};

// The pattern of a rule: OpenSSL's merged masks, and a single cipher when a word named one.
struct Pattern {
  uint32_t mkey = 0, auth = 0, enc = 0, mac = 0, strength = 0;
  uint16_t min_tls = 0;
  int32_t cipher = -1;   // index into kSuites
};

// Merges one mask as ssl_cipher_process_rulestr does: the first word sets it, later ones narrow it; false when nothing is left.
bool merge(uint32_t* mask, uint32_t with) {
  if (!with) return true;
  *mask = *mask ? (*mask & with) : with;
  return *mask != 0;
}

bool matches(const Pattern& p, const Suite& s, uint32_t index) {
  if (p.cipher >= 0 && static_cast<uint32_t>(p.cipher) != index) return false;
  return (!p.mkey || (p.mkey & s.mkey)) && (!p.auth || (p.auth & s.auth)) && (!p.enc || (p.enc & s.enc)) && (!p.mac || (p.mac & s.mac)) &&
         (!p.min_tls || p.min_tls == s.min_tls) && (!p.strength || (p.strength & s.strength));
}

// OpenSSL's co_list: the suites in their current order, which are in the list (killed ones leave it) and which are active.
struct CipherList {
  uint8_t order[kSuiteCount];
  uint32_t count = kSuiteCount;
  bool active[kSuiteCount] = {};
  CipherList() {
    for (uint32_t i = 0; i < kSuiteCount; ++i) order[i] = static_cast<uint8_t>(i);
  }
  void move_to_end(uint32_t at) {
    const uint8_t v = order[at];
    for (uint32_t i = at; i + 1 < count; ++i) order[i] = order[i + 1];
    order[count - 1] = v;
  }
  void move_to_front(uint32_t at) {
    const uint8_t v = order[at];
    for (uint32_t i = at; i > 0; --i) order[i] = order[i - 1];
    order[0] = v;
  }
  void remove(uint32_t at) {
    for (uint32_t i = at; i + 1 < count; ++i) order[i] = order[i + 1];
    --count;
  }
};

enum class Rule : uint8_t { Add, Delete, Order, Kill };

// ssl_cipher_apply_rule for the suites the pattern matches.
void apply(CipherList& list, const Pattern& p, Rule rule) {
  if (rule == Rule::Delete) {
    // (from the end backwards, each deleted one moved to the front: they keep their order there for a later add)
    uint8_t snapshot[kSuiteCount];
    const uint32_t n = list.count;
    for (uint32_t i = 0; i < n; ++i) snapshot[i] = list.order[i];
    for (uint32_t k = n; k-- > 0;) {
      const uint8_t s = snapshot[k];
      if (!matches(p, kSuites[s], s) || !list.active[s]) continue;
      list.active[s] = false;
      for (uint32_t i = 0; i < list.count; ++i)
        if (list.order[i] == s) {
          list.move_to_front(i);
          break;
        }
    }
    return;
  }
  if (rule == Rule::Kill) {
    for (uint32_t i = 0; i < list.count;) {
      const uint8_t s = list.order[i];
      if (matches(p, kSuites[s], s)) {
        list.active[s] = false;
        list.remove(i);
      } else {
        ++i;
      }
    }
    return;
  }
  // add (inactive ones) or order (active ones): moved to the end, in their order; each one is looked at once
  uint8_t snapshot[kSuiteCount];
  const uint32_t n = list.count;
  for (uint32_t i = 0; i < n; ++i) snapshot[i] = list.order[i];
  for (uint32_t k = 0; k < n; ++k) {
    const uint8_t s = snapshot[k];
    if (!matches(p, kSuites[s], s)) continue;
    if ((rule == Rule::Add) == list.active[s]) continue;
    list.active[s] = true;
    for (uint32_t i = 0; i < list.count; ++i)
      if (list.order[i] == s) {
        list.move_to_end(i);
        break;
      }
  }
}

// @STRENGTH: a stable sort by strength bits, strongest first (ssl_cipher_strength_sort moves each strength to the end, highest first).
void strength_sort(CipherList& list) {
  static constexpr uint16_t kBits[] = {256, 128};
  for (uint16_t bits : kBits) {
    uint8_t snapshot[kSuiteCount];
    const uint32_t n = list.count;
    for (uint32_t i = 0; i < n; ++i) snapshot[i] = list.order[i];
    for (uint32_t k = 0; k < n; ++k) {
      const uint8_t s = snapshot[k];
      if (!list.active[s] || kSuites[s].bits != bits) continue;
      for (uint32_t i = 0; i < list.count; ++i)
        if (list.order[i] == s) {
          list.move_to_end(i);
          break;
        }
    }
  }
}

bool item_separator(char c) { return c == ':' || c == ' ' || c == ';' || c == ','; }
bool word_char(char c) {
  return uint32_t((c | 0x20) - 'a') < 26 || uint32_t(c - '0') < 10 || c == '-' || c == '_' || c == '.' || c == '=';
}

// ssl_cipher_process_rulestr.
bool process(StringView rules, CipherList& list, int* level, const char** why) {
  uint64_t at = 0;
  while (at < rules.size()) {
    const char first = rules[at];
    if (item_separator(first)) {
      ++at;
      continue;
    }
    Rule rule = Rule::Add;
    bool special = false;
    if (first == '-') rule = Rule::Delete;
    else if (first == '+') rule = Rule::Order;
    else if (first == '!') rule = Rule::Kill;
    else if (first == '@') special = true;
    if (rule != Rule::Add || special) ++at;
    Pattern pattern;
    bool found = true;
    StringView command;
    for (;;) {
      const uint64_t start = at;
      while (at < rules.size() && word_char(rules[at])) ++at;
      if (at == start) [[unlikely]] {
        *why = "tls-cipher holds a character OpenSSL cannot read there (OpenSSL refuses the whole list)";
        return false;
      }
      const StringView word = rules.substr(start, at - start);
      if (special) {
        command = word;
        break;
      }
      const bool multi = at < rules.size() && rules[at] == '+';
      if (multi) ++at;
      // an alias, or one cipher
      const Alias* alias = nullptr;
      for (const Alias& a : kAliases)
        if (word.equals(a.name)) alias = &a;
      int32_t cipher = -1;
      for (uint32_t i = 0; i < kSuiteCount; ++i)
        if (word.equals(kSuites[i].openssl) || word.equals(kSuites[i].iana)) cipher = static_cast<int32_t>(i);
      if (alias) {
        found = merge(&pattern.mkey, alias->mkey) && merge(&pattern.auth, alias->auth) && merge(&pattern.enc, alias->enc) && merge(&pattern.mac, alias->mac) &&
                merge(&pattern.strength, alias->strength);
        if (found && alias->min_tls) {
          found = !pattern.min_tls || pattern.min_tls == alias->min_tls;
          pattern.min_tls = alias->min_tls;
        }
      } else if (cipher >= 0) {
        const Suite& s = kSuites[cipher];
        found = merge(&pattern.mkey, s.mkey) && merge(&pattern.auth, s.auth) && merge(&pattern.enc, s.enc) && merge(&pattern.mac, s.mac);
        pattern.cipher = cipher;
      } else {
        // (a word that names nothing here: an OpenSSL cipher this TLS does not have, or a word OpenSSL does not know; either way the rule
        // changes none of these suites, and OpenSSL reads no further words of an unknown one)
        found = false;
      }
      if (!found || !multi) break;
    }
    if (special) {
      if (command.equals("STRENGTH")) {
        strength_sort(list);
      } else if (command.size() == 10 && command.starts_with("SECLEVEL=") && uint32_t(command[9] - '0') <= 5) {
        *level = command[9] - '0';
      } else [[unlikely]] {
        *why = "tls-cipher has an @ command OpenSSL does not know (STRENGTH and SECLEVEL=0 to 5 are)";
        return false;
      }
    } else if (found) {
      apply(list, pattern, rule);
    }
    // (the rest of the item, after an @ command or a word that was not found; after a rule that was applied, OpenSSL goes on reading
    // where it stopped, so a character it cannot read there is an error)
    if (special || !found)
      while (at < rules.size() && !item_separator(rules[at])) ++at;
  }
  return true;
}

// OpenVPN's tls_get_cipher_name_pair: an OpenSSL name, or an IANA name with dashes, as the OpenSSL name (exact, as OpenVPN compares).
StringView openvpn_translation(StringView token) {
  for (const Suite& s : kSuites) {
    if (token.equals(s.openssl)) return StringView(s.openssl);
    const StringView iana(s.iana);
    if (token.size() != iana.size()) continue;
    bool same = true;
    for (uint64_t i = 0; i < iana.size(); ++i) same &= token[i] == (iana[i] == '_' ? '-' : iana[i]);
    if (same) return StringView(s.openssl);
  }
  return token;
}

}  // namespace

bool parse_tls_cipher(StringView text, TlsCipherChoice* out, const char** why) {
  *out = TlsCipherChoice();
  const char* reason = "";
  CipherList list;
  int level = -1;
  StringView rules = text;
  // OpenVPN's default list (tls_ctx_restrict_ciphers with none given)
  if (rules.empty()) rules = "DEFAULT:!EXP:!LOW:!MEDIUM:!kDH:!kECDH:!DSS:!PSK:!SRP:!kRSA";
  // OpenVPN's translation, one ':'-separated token at a time, into the string OpenSSL gets (at most 4096 bytes, as OpenVPN's buffer)
  char buffer[4096];
  uint64_t used = 0;
  StringView rest = rules, token;
  bool first_token = true;
  while (rest.next_token(':', &token)) {
    const StringView name = openvpn_translation(token);
    if (used + name.size() + 1 > sizeof buffer) [[unlikely]] {
      *why = "tls-cipher is too long (OpenVPN takes at most 4095 characters)";
      return false;
    }
    if (!first_token) buffer[used++] = ':';
    for (char c : name) buffer[used++] = c;
    first_token = false;
  }
  StringView openssl(buffer, used);
  // "DEFAULT" at the start: OpenSSL's default list first
  if (openssl.starts_with("DEFAULT")) {
    if (!process("ALL:!COMPLEMENTOFDEFAULT:!eNULL", list, &level, &reason)) [[unlikely]] {
      *why = reason;
      return false;
    }
    openssl = openssl.substr(7);
    if (openssl.starts_with(':')) openssl = openssl.substr(1);
  }
  if (!process(openssl, list, &level, &reason)) [[unlikely]] {
    *why = reason;
    return false;
  }
  for (uint32_t i = 0; i < list.count; ++i) {
    const uint8_t s = list.order[i];
    if (list.active[s]) out->suites[out->count++] = kSuites[s].id;
  }
  out->security_level = level;
  return true;
}

void parse_tls_ciphersuites(StringView text, uint16_t (&ids)[kMaxTlsSuites], uint32_t* count) {
  static constexpr struct {
    uint16_t id;
    const char* name;
  } kTls13[] = {{0x1302, "TLS_AES_256_GCM_SHA384"}, {0x1303, "TLS_CHACHA20_POLY1305_SHA256"}, {0x1301, "TLS_AES_128_GCM_SHA256"}};
  *count = 0;
  if (text.empty()) {
    for (const auto& s : kTls13) ids[(*count)++] = s.id;
    return;
  }
  StringView rest = text, item;
  while (rest.next_token(':', &item)) {
    for (const auto& s : kTls13) {
      const StringView name(s.name);
      if (item.size() != name.size()) continue;
      bool same = true;
      for (uint64_t i = 0; i < name.size(); ++i) same &= (item[i] == '-' ? '_' : item[i]) == name[i];   // (OpenVPN turns '-' into '_')
      bool dup = false;
      for (uint32_t i = 0; i < *count; ++i) dup |= ids[i] == s.id;
      if (same && !dup && *count < kMaxTlsSuites) ids[(*count)++] = s.id;
    }
  }
}

bool parse_tls_groups(StringView text, TlsGroupChoice* out, const char** why) {
  *out = TlsGroupChoice();
  // the names OpenSSL 3's default provider has (tlsname and realname), and the group this TLS speaks for each (0: none)
  static constexpr struct {
    const char* name;
    uint16_t id;     // the TLS NamedGroup
    bool spoken;
  } kGroups[] = {
      {"x25519", 0x001d, true},       {"secp256r1", 0x0017, true},     {"P-256", 0x0017, true},        {"prime256v1", 0x0017, true},
      {"secp384r1", 0x0018, true},    {"P-384", 0x0018, true},         {"secp521r1", 0x0019, true},    {"P-521", 0x0019, true},
      {"x448", 0x001e, true},         {"ffdhe2048", 0x0100, true},     {"ffdhe3072", 0x0101, true},    {"ffdhe4096", 0x0102, true},
      {"ffdhe6144", 0x0103, true},    {"ffdhe8192", 0x0104, true},     {"brainpoolP256r1", 0x001a, true}, {"brainpoolP384r1", 0x001b, true},
      {"brainpoolP512r1", 0x001c, true}, {"brainpoolP256r1tls13", 0x001f, true}, {"brainpoolP384r1tls13", 0x0020, true},
      {"brainpoolP512r1tls13", 0x0021, true}, {"secp224r1", 0x0015, false}, {"P-224", 0x0015, false}, {"secp192r1", 0x0013, false},
      {"P-192", 0x0013, false},       {"prime192v1", 0x0013, false},   {"secp256k1", 0x0016, false},   {"secp224k1", 0x0014, false},
      {"secp192k1", 0x0012, false},   {"secp160k1", 0x000f, false},    {"secp160r1", 0x0010, false},   {"secp160r2", 0x0011, false},
      {"sect163k1", 0x0001, false},   {"sect163r1", 0x0002, false},    {"sect163r2", 0x0003, false},   {"sect193r1", 0x0004, false},
      {"sect193r2", 0x0005, false},   {"sect233k1", 0x0006, false},    {"sect233r1", 0x0007, false},   {"sect239k1", 0x0008, false},
      {"sect283k1", 0x0009, false},   {"sect283r1", 0x000a, false},    {"sect409k1", 0x000b, false},   {"sect409r1", 0x000c, false},
      {"sect571k1", 0x000d, false},   {"sect571r1", 0x000e, false},    {"MLKEM512", 0x0200, false},    {"MLKEM768", 0x0201, false},
      {"MLKEM1024", 0x0202, false},   {"X25519MLKEM768", 0x11ec, false}, {"SecP256r1MLKEM768", 0x11eb, false},
      {"SecP384r1MLKEM1024", 0x11ed, false},
  };
  uint16_t seen[64];
  uint32_t seen_count = 0;
  StringView rest = text, item;
  // (OpenSSL 3's tls1_set_groups_list: CONF_parse_list with spaces trimmed; an empty name is an error)
  const StringView all = text.trimmed();
  if (all.starts_with(':') || all.ends_with(':')) [[unlikely]] {
    *why = "tls-groups has an empty name (OpenSSL refuses the whole list)";
    return false;
  }
  while (rest.next_token(':', &item)) {
    item = item.trimmed();
    if (item.empty() && all.empty()) break;
    if (item.empty() || item == "?") [[unlikely]] {
      *why = "tls-groups has an empty name (OpenSSL refuses the whole list)";
      return false;
    }
    const bool optional = item[0] == '?';
    if (optional) item = item.substr(1);
    uint16_t id = 0;
    bool spoken = false, known = false;
    for (const auto& g : kGroups)
      if (item.equals_ignore_case(g.name)) {
        id = g.id;
        spoken = g.spoken;
        known = true;
      }
    if (!known) {
      if (optional) continue;
      *why = "tls-groups names a group OpenSSL does not know (OpenSSL refuses the whole list)";
      return false;
    }
    for (uint32_t i = 0; i < seen_count; ++i)
      if (seen[i] == id) [[unlikely]] {
        *why = "tls-groups names a group twice (OpenSSL refuses the whole list)";
        return false;
      }
    if (seen_count >= sizeof seen / sizeof seen[0]) [[unlikely]] {
      *why = "tls-groups names too many groups";
      return false;
    }
    seen[seen_count++] = id;
    if (!spoken || out->count >= kMaxTlsGroups) {
      ++out->left_out;
      continue;
    }
    out->groups[out->count++] = id;
  }
  if (seen_count == 0) [[unlikely]] {
    *why = "tls-groups names no group";
    return false;
  }
  return true;
}

namespace {
// OpenSSL 3's security bits for a level (ssl_get_security_level_bits): 0 for level 0.
uint32_t level_bits(int level) {
  static constexpr uint32_t kBits[] = {0, 80, 112, 128, 192, 256};
  return level <= 0 ? 0 : kBits[level > 5 ? 5 : level];
}
}  // namespace

bool tls_suite_allowed_at(uint16_t suite, int level) {
  const uint32_t min = level_bits(level);
  for (const Suite& s : kSuites) {
    if (s.id != suite) continue;
    if (s.bits < min) return false;
    if (min > 160 && (s.mac & mSHA1)) return false;   // (SHA-1's HMAC counts 160 bits)
    return true;
  }
  return (suite == 0x1301 ? 128u : 256u) >= min;   // (TLS 1.3: TLS_AES_128_GCM_SHA256 has 128 bits, the others 256)
}

bool tls_group_allowed_at(uint16_t group, int level) {
  // OpenSSL 3's security bits of each group (the default provider's TLS group table): X25519, P-256 and brainpoolP256r1 128, X448 224, P-384
  // and brainpoolP384r1 192, P-521 and brainpoolP512r1 256, ffdhe2048 112, ffdhe3072 to ffdhe6144 128, ffdhe8192 192
  uint32_t bits = 128;
  switch (group) {
    case 0x001e: bits = 224; break;
    case 0x0018: case 0x001b: case 0x0020: case 0x0104: bits = 192; break;
    case 0x0019: case 0x001c: case 0x0021: bits = 256; break;
    case 0x0100: bits = 112; break;
    default: break;
  }
  return bits >= level_bits(level);
}

uint32_t tls_min_rsa_bits_at(int level) {
  static constexpr uint32_t kRsa[] = {0, 1024, 2048, 3072, 7680, 15360};
  return level <= 0 ? 0 : kRsa[level > 5 ? 5 : level];
}

bool tls_sha1_signatures_at(int level) { return level <= 0; }

bool serial_to_decimal(ConstByteView serial, String* out) {
  out->clear();
  constexpr uint64_t kMaxBytes = 128;
  if (serial.empty() || serial.size() > kMaxBytes) [[unlikely]] return false;
  // the magnitude: the bytes, or their two's complement negation for a negative number
  uint8_t magnitude[kMaxBytes];
  const uint32_t size = static_cast<uint32_t>(serial.size());
  const bool negative = (serial[0] & 0x80) != 0;
  for (uint32_t i = 0; i < size; ++i) magnitude[i] = negative ? static_cast<uint8_t>(~serial[i]) : serial[i];
  if (negative) {
    for (uint32_t i = size; i-- > 0;)   // (+1, from the low end)
      if (++magnitude[i] != 0) break;
  }
  // digits, least significant first: divide by 10 until nothing is left (at most 309 digits for 128 bytes)
  char digits[320];
  uint32_t count = 0, start = 0;
  while (start < size && magnitude[start] == 0) ++start;
  while (start < size) {
    uint32_t remainder = 0;
    for (uint32_t i = start; i < size; ++i) {
      const uint32_t value = remainder << 8 | magnitude[i];
      magnitude[i] = static_cast<uint8_t>(value / 10);
      remainder = value % 10;
    }
    digits[count++] = static_cast<char>('0' + remainder);
    while (start < size && magnitude[start] == 0) ++start;
  }
  if (count == 0) digits[count++] = '0';
  bool ok = !negative || out->push_back('-');
  while (ok && count > 0) ok = out->push_back(digits[--count]);
  return ok;
}

}  // namespace network::vpn::openvpn
