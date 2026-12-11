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

// OpenVPN 2.6's TLS options as OpenVPN built with OpenSSL 3 reads them, for the suites and groups this TLS (Network/Tls) has:
//
// tls-cipher: OpenVPN first replaces each ':'-separated name that is in its translation table (an OpenSSL name, or an IANA name with
// dashes, "TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256") by the OpenSSL name, then hands the string to SSL_CTX_set_cipher_list, which this
// evaluates as OpenSSL's ssl_cipher_process_rulestr does: items separated by ':', ' ', ';' or ','; "DEFAULT" at the start stands for
// "ALL:!COMPLEMENTOFDEFAULT:!eNULL"; each item is a rule (none: add, '-': delete, '+': move to the end, '!': delete for good, '@': a command,
// STRENGTH or SECLEVEL=n) on the ciphers that match all of its '+'-joined words (aliases: ALL, HIGH, FIPS, ECDHE, EECDH, kECDHE, ECDH,
// aRSA, aECDSA, ECDSA, AES, AES128, AES256, AESGCM, CHACHA20, CBC, SHA1, SHA, SHA256, SHA384, TLSv1, TLSv1.0, TLSv1.2, and the ciphers'
// own OpenSSL and IANA names; case matters, as in OpenSSL). Added ciphers go to the end in OpenSSL's own order (the order of
// "openssl ciphers ALL"); a word that names nothing this TLS has makes its rule do nothing, as an unknown word does in OpenSSL. An
// unknown @ command or a character OpenSSL cannot read is an error, as OpenSSL refuses the whole list.
//
// tls-ciphersuites: names separated by ':', dashes taken as underscores; names that are not TLS 1.3 suites this TLS has are left out
// (OpenSSL 3 ignores unknown ones).
//
// tls-groups: SSL_CTX_set1_groups_list's names, any case: X25519, X448, P-256 / prime256v1 / secp256r1, P-384 / secp384r1, P-521 /
// secp521r1, ffdhe2048 to ffdhe8192, brainpoolP256r1 / brainpoolP384r1 / brainpoolP512r1 (TLS 1.2) and their *tls13 code points (TLS 1.3);
// groups OpenSSL has that this TLS does not (secp224r1, the binary curves, ML-KEM and the hybrids) are left out; an unknown name is an error
// unless it starts with '?', and a group named twice is an error, as in OpenSSL.
//
// The security level (OpenVPN's default tls-cert-profile, "legacy", is level 1; @SECLEVEL=n in tls-cipher sets another) leaves out the
// suites and groups weaker than it, and sets the smallest RSA key and whether SHA-1 signatures are accepted (OpenSSL 3's
// ssl_security_default_callback).
#pragma once
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace network::vpn::openvpn {

constexpr uint32_t kMaxTlsSuites = 32;

// What tls-cipher leaves: the TLS 1.2 suites in the order OpenSSL would offer them, and the security level it set (-1: none).
struct TlsCipherChoice {
  uint16_t suites[kMaxTlsSuites] = {};
  uint32_t count = 0;
  int security_level = -1;
};

// tls-cipher `text` ("" : OpenVPN's default, "DEFAULT:!EXP:!LOW:!MEDIUM:!kDH:!kECDH:!DSS:!PSK:!SRP:!kRSA"). False, with *why, when OpenSSL
// would refuse the string. The list may be empty (nothing this TLS has is chosen).
[[nodiscard]] bool parse_tls_cipher(StringView text, TlsCipherChoice* out, const char** why);

// tls-ciphersuites `text` ("" : OpenSSL's default, TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256) into
// ids[*count], in its order. The list may be empty.
void parse_tls_ciphersuites(StringView text, uint16_t (&ids)[kMaxTlsSuites], uint32_t* count);

constexpr uint32_t kMaxTlsGroups = 16;   // (what TlsSocket keeps of TlsConfig::groups)
struct TlsGroupChoice {
  uint16_t groups[kMaxTlsGroups] = {};   // TLS NamedGroup numbers, best first
  uint32_t count = 0;
  uint32_t left_out = 0;     // groups named that OpenSSL has and this TLS does not
};

// tls-groups `text`. False, with *why, when OpenSSL would refuse it (an unknown name, one named twice, nothing at all).
[[nodiscard]] bool parse_tls_groups(StringView text, TlsGroupChoice* out, const char** why);

// What a security level (0 to 5) allows.
[[nodiscard]] bool tls_suite_allowed_at(uint16_t suite, int level);
[[nodiscard]] bool tls_group_allowed_at(uint16_t group, int level);
[[nodiscard]] uint32_t tls_min_rsa_bits_at(int level);
[[nodiscard]] bool tls_sha1_signatures_at(int level);

// crl-verify dir: a certificate's serial number (the DER INTEGER's content: big-endian two's complement) in decimal, as OpenSSL's BN_bn2dec
// writes it for OpenVPN's verify_check_crl_dir ("-" before a negative one; "0"). False for an empty number or one longer than 128 bytes
// (RFC 5280 allows 20), or out of memory.
[[nodiscard]] bool serial_to_decimal(ConstByteView serial, String* out);

}  // namespace network::vpn::openvpn
