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

// PKCS #12 (RFC 7292) files, ".p12" / ".pfx": a private key and certificates under a password, as OpenSSL, Windows and Java write them.
//
// What is read:
//  - PFX { version 3, authSafe, macData OPTIONAL }, in DER or BER (indefinite lengths and constructed OCTET STRINGs, as Windows and Java
//    write them), with bounds on the nesting depth, the sizes and the iteration counts (kPkcs12MaxIterations).
//  - Password integrity: the MacData HMAC (RFC 7292 appendix B, key id 3) with MD5, SHA-1, SHA-224, SHA-256, SHA-384 or SHA-512, and PBMAC1
//    (RFC 9579: PBKDF2, then HMAC-SHA-1/224/256/384/512). Public-key integrity (an authSafe of type signedData) is Unsupported.
//  - Password privacy: AuthenticatedSafe ContentInfos of type data and encryptedData; envelopedData (public-key privacy) is Unsupported.
//  - Encryption, for encryptedData and pkcs8ShroudedKeyBag: PBES2 (RFC 8018) with PBKDF2 (HMAC-SHA-1, -224, -256, -384, -512) and AES-128/
//    192/256-CBC, DES-EDE3-CBC, DES-CBC or RC2-CBC; PBES1 (pbeWithMD5AndDES-CBC, pbeWithMD5AndRC2-CBC, pbeWithSHA1AndDES-CBC,
//    pbeWithSHA1AndRC2-CBC); the PKCS #12 PBE (RFC 7292 appendix C): SHA-1 with 128- and 40-bit RC4, 3-key and 2-key triple DES, 128- and
//    40-bit RC2. Anything else is Unsupported.
//  - Bags: keyBag, pkcs8ShroudedKeyBag, certBag (x509Certificate; sdsiCertificate is skipped), safeContentsBag (nested up to 8 deep);
//    crlBag and secretBag are skipped. The localKeyId attribute pairs a key with its certificate.
//
// Passwords: `password` is UTF-8 text. The PKCS #12 MAC and PBE take it as a BMPString (UTF-16 big endian with two zero bytes at the end;
// text that is not valid UTF-8 is taken byte by byte as ISO 8859-1, as OpenSSL does); PBES2, PBES1 and PBMAC1 take the UTF-8 bytes as they
// are. An empty password is tried both as no bytes at all and as the BMPString 00 00, as OpenSSL's PKCS12_parse does, and whichever
// verifies the MAC (or, without a MAC, decrypts) is used.
//
// More than one key: the first key bag is the key, later ones are skipped (OpenSSL's PKCS12_parse does the same).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace crypto {

enum class Pkcs12Status : uint8_t {
  Ok,
  WrongPassword,   // the MAC does not verify, or (without a MAC) the decrypted data has bad padding or is not what it should be
  Malformed,       // not a PKCS #12 file, or a damaged one
  Unsupported,     // an algorithm or a mode (public-key integrity or privacy) that is not implemented
  OutOfMemory,
};
const char* pkcs12_status_name(Pkcs12Status status);

// Iteration counts above this are refused (Unsupported) so that a file cannot make the machine derive keys for minutes.
constexpr uint64_t kPkcs12MaxIterations = 10'000'000;
// Files above this size are refused (Malformed).
constexpr uint64_t kPkcs12MaxSize = uint64_t{64} << 20;

struct Pkcs12Contents {
  explicit Pkcs12Contents(allocators::IAllocator& allocator);
  ~Pkcs12Contents();   // overwrites the key
  Pkcs12Contents(const Pkcs12Contents&) = delete;
  Pkcs12Contents& operator=(const Pkcs12Contents&) = delete;
  // Empties it (and overwrites the key).
  void clear();

  // The key as an unencrypted PKCS #8 PrivateKeyInfo (RFC 5208), in DER (a BER key is re-encoded; SET OF elements keep their order); empty
  // when the bundle has none.
  ByteBuffer private_key;
  // Every x509Certificate certBag (each certificate's DER as the bag holds it, re-encoded to DER if it was BER), in the order they appear.
  List<UniquePointer<ByteBuffer>> certificates;
  // The certificate whose localKeyId attribute equals the key's; when no certificate's does (or the key has none), the certificate whose
  // public key is the key's (RSA, and EC keys that carry their public key: OpenSSL's X509_check_private_key); -1 when none matches.
  int32_t key_certificate = -1;
};

// Reads a PFX. `password` is UTF-8 text as the user typed it (empty: no password). On Ok, `out` holds what the file has; on any other result
// it is left empty.
[[nodiscard]] Pkcs12Status pkcs12_parse(ConstByteView der, StringView password, allocators::IAllocator& allocator, Pkcs12Contents* out);

// Whether `der` has the outer shape of a PFX (version 3, authSafe ContentInfo of type data or signedData, an optional MacData, nothing
// after it) without decrypting anything: for an importer to refuse something that is not a PKCS #12 file before a password is known.
[[nodiscard]] bool pkcs12_well_formed(ConstByteView der);

}  // namespace crypto
