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

#include "Crypto/Pkcs12.hpp"
#include "Crypto/Crypto.hpp"
#include "Crypto/Kdf.hpp"
#include "Crypto/Rc4.hpp"
#include "Crypto/X509.hpp"
#include "Utility/Move.hpp"

namespace crypto {

namespace {

using Status = Pkcs12Status;

constexpr uint32_t kMaxBerDepth = 32;            // nesting of constructed elements the BER reader follows
constexpr uint32_t kMaxSafeContentsDepth = 8;    // safeContentsBag inside safeContentsBag
constexpr uint32_t kMaxBags = 8192;
constexpr uint64_t kMaxSaltSize = uint64_t{1} << 16;
constexpr uint32_t kMaxMacKey = 256;             // PBMAC1's keyLength

// Overwrites secrets in a way the compiler does not drop.
void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
// Zeroes a cipher's key schedule. The one place an object is looked at as bytes: T is trivially copyable (arrays of integers), so every byte
// of it may be written.
template <class T>
void wipe_object(T& object) {
  static_assert(__is_trivially_copyable(T));
  wipe(ByteView(reinterpret_cast<uint8_t*>(&object), sizeof object));
}

// ---- OIDs (contents)

constexpr uint8_t kOidData[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x01};            // 1.2.840.113549.1.7.1
constexpr uint8_t kOidSignedData[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x02};
constexpr uint8_t kOidEncryptedData[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x06};
constexpr uint8_t kOidBagPrefix[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x0c, 0x0a, 0x01};  // 1.2.840.113549.1.12.10.1.n
constexpr uint8_t kOidX509Certificate[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x16, 0x01};
constexpr uint8_t kOidLocalKeyId[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x15};
constexpr uint8_t kOidPkcs12PbePrefix[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x0c, 0x01};  // 1.2.840.113549.1.12.1.n
constexpr uint8_t kOidPkcs5Prefix[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x05};           // 1.2.840.113549.1.5.n
constexpr uint8_t kPkcs5Md5Des = 3, kPkcs5Md5Rc2 = 6, kPkcs5Sha1Des = 10, kPkcs5Sha1Rc2 = 11, kPkcs5Pbkdf2 = 12, kPkcs5Pbes2 = 13, kPkcs5Pbmac1 = 14;
constexpr uint8_t kOidDigestPrefix[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02};                // 1.2.840.113549.2.n: 5 MD5, 7..11 HMAC
constexpr uint8_t kOidSha1[] = {0x2b, 0x0e, 0x03, 0x02, 0x1a};
constexpr uint8_t kOidSha2Prefix[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02};             // 2.16.840.1.101.3.4.2.n
constexpr uint8_t kOidAesPrefix[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x01};              // 2.16.840.1.101.3.4.1.n
constexpr uint8_t kOidDesEde3Cbc[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x03, 0x07};
constexpr uint8_t kOidRc2Cbc[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x03, 0x02};
constexpr uint8_t kOidDesCbc[] = {0x2b, 0x0e, 0x03, 0x02, 0x07};
constexpr uint8_t kOidRsaEncryption[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01};
constexpr uint8_t kOidEcPublicKey[] = {0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01};

enum Bag : uint8_t { kKeyBag = 1, kShroudedKeyBag = 2, kCertBag = 3, kCrlBag = 4, kSecretBag = 5, kSafeContentsBag = 6 };

template <uint64_t N>
bool oid_is(ConstByteView oid, const uint8_t (&known)[N]) { return oid.equals(ConstByteView(known)); }
// Is `oid` `prefix` and one more arc below 128? Its value into *arc.
template <uint64_t N>
bool oid_arc(ConstByteView oid, const uint8_t (&prefix)[N], uint8_t* arc) {
  if (oid.size() != N + 1 || !oid.first(N).equals(ConstByteView(prefix)) || (oid[N] & 0x80)) return false;
  *arc = oid[N];
  return true;
}

// ---- BER (X.690): definite and indefinite lengths, low tag numbers

constexpr uint8_t kInteger = 0x02, kBitString = 0x03, kOctetString = 0x04, kNull = 0x05, kOid = 0x06, kSequence = 0x30, kSet = 0x31;
constexpr uint8_t kConstructed = 0x20, kContext0 = 0xa0;

struct Ber {
  uint8_t tag = 0;
  ConstByteView content;   // without the end-of-contents octets of an indefinite length
  ConstByteView whole;     // tag, length, content (and end-of-contents)
};

// Measures the element at the front of `in`. An indefinite length is found by walking the elements inside up to the end-of-contents
// octets, `depth` levels down already.
[[nodiscard]] bool measure(ConstByteView in, uint32_t depth, Ber* out) {
  if (in.size() < 2) [[unlikely]] return false;
  const uint8_t tag = in[0];
  if ((tag & 0x1f) == 0x1f || tag == 0) [[unlikely]] return false;   // (high tag numbers are not used in these formats; 00 ends contents)
  const uint8_t first = in[1];
  if (first == 0x80) {
    if (!(tag & kConstructed) || depth >= kMaxBerDepth) [[unlikely]] return false;
    ConstByteView rest = in.subview(2);
    uint64_t used = 0;
    while (true) {
      if (rest.size() < 2) [[unlikely]] return false;
      if (rest[0] == 0 && rest[1] == 0) break;
      Ber child;
      if (!measure(rest, depth + 1, &child)) [[unlikely]] return false;
      used += child.whole.size();
      rest = rest.subview(child.whole.size());
    }
    out->tag = tag;
    out->content = in.subview(2, used);
    out->whole = in.first(used + 4);
    return true;
  }
  uint64_t length = first, header = 2;
  if (first & 0x80) {
    const uint32_t bytes = first & 0x7f;
    if (bytes > 8 || in.size() - 2 < bytes) [[unlikely]] return false;
    length = 0;
    for (uint32_t i = 0; i < bytes; ++i) {
      if (length >> 56) [[unlikely]] return false;
      length = length << 8 | in[2 + i];
    }
    header = 2 + bytes;
  }
  if (length > in.size() - header) [[unlikely]] return false;
  out->tag = tag;
  out->content = in.subview(header, length);
  out->whole = in.first(header + length);
  return true;
}

[[nodiscard]] bool read(ConstByteView* in, Ber* out) {
  if (!measure(*in, 0, out)) [[unlikely]] return false;
  *in = in->subview(out->whole.size());
  return true;
}
[[nodiscard]] bool expect(ConstByteView* in, uint8_t tag, Ber* out) { return read(in, out) && out->tag == tag; }
// The one element `bytes` holds, with nothing after it.
[[nodiscard]] bool single(ConstByteView bytes, uint8_t tag, Ber* out) {
  ConstByteView in = bytes;
  return expect(&in, tag, out) && in.empty();
}

// A non-negative INTEGER that fits in 64 bits.
[[nodiscard]] bool number(const Ber& e, uint64_t* out) {
  if (e.tag != kInteger || e.content.empty() || (e.content[0] & 0x80)) [[unlikely]] return false;
  uint64_t v = 0;
  for (uint8_t b : e.content) {
    if (v >> 56) [[unlikely]] return false;
    v = v << 8 | b;
  }
  *out = v;
  return true;
}

// Calls sink(piece) for each primitive piece of the string `e` (an element of universal string type `base`, or one with an implicit tag
// standing for it, primitive or constructed of `base` pieces), in order. False if a piece is something else.
template <class F>
[[nodiscard]] bool string_pieces(const Ber& e, uint8_t base, uint32_t depth, F&& sink) {
  if (!(e.tag & kConstructed)) return sink(e.content);
  if (depth >= kMaxBerDepth) [[unlikely]] return false;
  ConstByteView in = e.content;
  while (!in.empty()) {
    Ber piece;
    if (!read(&in, &piece) || (piece.tag & ~kConstructed) != base) [[unlikely]] return false;
    if (!string_pieces(piece, base, depth + 1, sink)) [[unlikely]] return false;
  }
  return true;
}

// Buffers for what has to be put together (constructed strings) or decrypted while a file is read. They are overwritten when they go.
class Scratch {
 public:
  explicit Scratch(allocators::IAllocator& allocator) : allocator_(allocator), buffers_(allocator) {}
  ~Scratch() {
    for (UniquePointer<ByteBuffer>& b : buffers_) wipe(b->writable_view());
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;

  // An empty buffer with room for `size` bytes, so that filling it never moves it (which would leave a copy behind). nullptr if memory ran out.
  ByteBuffer* make(uint64_t size) {
    UniquePointer<ByteBuffer> buffer = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!buffer || !buffer->reserve_more(size)) [[unlikely]] return nullptr;
    ByteBuffer* raw = buffer.get();
    if (!buffers_.push_back(util::move(buffer))) [[unlikely]] return nullptr;
    return raw;
  }

  // The value of the OCTET STRING `e` (any tag: implicit tags are the caller's to check): its content when it is primitive, its pieces put
  // together in a buffer from here when it is constructed.
  [[nodiscard]] Status octets(const Ber& e, ConstByteView* out) {
    if (!(e.tag & kConstructed)) {
      *out = e.content;
      return Status::Ok;
    }
    uint64_t size = 0;
    if (!string_pieces(e, kOctetString, 0, [&](ConstByteView piece) { size += piece.size(); return true; })) [[unlikely]] return Status::Malformed;
    ByteBuffer* buffer = make(size);
    if (!buffer) [[unlikely]] return Status::OutOfMemory;
    if (!string_pieces(e, kOctetString, 0, [&](ConstByteView piece) { return buffer->append(piece); })) [[unlikely]] return Status::OutOfMemory;
    *out = buffer->view();
    return Status::Ok;
  }

 private:
  allocators::IAllocator& allocator_;
  List<UniquePointer<ByteBuffer>> buffers_;
};

// ---- BER to DER: definite minimal lengths, constructed strings made primitive, BOOLEAN TRUE as FF (SET OF elements keep their order)

// Is `tag` a universal string type that BER may send in pieces?
bool string_type(uint8_t tag) {
  if ((tag & 0xc0) != 0) return false;
  const uint8_t n = tag & 0x1f;
  return n == 3 || n == 4 || n == 12 || (n >= 18 && n <= 22) || (n >= 25 && n <= 28) || n == 30;
}

uint64_t header_size(uint64_t length) {
  uint64_t size = 2;
  for (uint64_t v = length; length >= 0x80 && v; v >>= 8) ++size;
  return size;
}

// The size of `e` in DER (its content's into *content), or false if it cannot be re-encoded.
[[nodiscard]] bool der_size(const Ber& e, uint32_t depth, uint64_t* content, uint64_t* whole) {
  uint64_t size = 0;
  if (string_type(e.tag) && (e.tag & kConstructed)) {
    const uint8_t base = e.tag & ~kConstructed;
    if (base == kBitString) {
      bool bad = false, have = false;
      uint8_t unused = 0;
      if (!string_pieces(e, base, depth, [&](ConstByteView piece) {
            if (piece.empty() || (have && unused != 0) || piece[0] > 7) bad = true;
            if (!piece.empty()) {
              unused = piece[0];
              size += piece.size() - 1;
            }
            have = true;
            return !bad;
          })) [[unlikely]] {
        return false;
      }
      ++size;   // the unused-bits octet
    } else if (!string_pieces(e, base, depth, [&](ConstByteView piece) { size += piece.size(); return true; })) [[unlikely]] {
      return false;
    }
  } else if (e.tag & kConstructed) {
    if (depth >= kMaxBerDepth) [[unlikely]] return false;
    ConstByteView in = e.content;
    while (!in.empty()) {
      Ber child;
      uint64_t child_content = 0, child_whole = 0;
      if (!read(&in, &child) || !der_size(child, depth + 1, &child_content, &child_whole)) [[unlikely]] return false;
      size += child_whole;
    }
  } else {
    size = e.content.size();
  }
  *content = size;
  *whole = header_size(size) + size;
  return true;
}

[[nodiscard]] bool put_header(uint8_t tag, uint64_t length, ByteBuffer* out) {
  if (!out->put8(tag)) [[unlikely]] return false;
  if (length < 0x80) return out->put8(static_cast<uint8_t>(length));
  uint32_t bytes = 0;
  for (uint64_t v = length; v; v >>= 8) ++bytes;
  if (!out->put8(static_cast<uint8_t>(0x80 | bytes))) [[unlikely]] return false;
  for (uint32_t i = bytes; i-- > 0;)
    if (!out->put8(static_cast<uint8_t>(length >> (8 * i)))) [[unlikely]] return false;
  return true;
}

// Writes `e` in DER (der_size() said it can be).
[[nodiscard]] bool der_write(const Ber& e, uint32_t depth, ByteBuffer* out) {
  uint64_t content = 0, whole = 0;
  if (!der_size(e, depth, &content, &whole)) [[unlikely]] return false;
  if (string_type(e.tag) && (e.tag & kConstructed)) {
    const uint8_t base = e.tag & ~kConstructed;
    if (!put_header(base, content, out)) [[unlikely]] return false;
    if (base == kBitString) {
      uint8_t unused = 0;
      (void)string_pieces(e, base, depth, [&](ConstByteView piece) { unused = piece[0]; return true; });
      if (!out->put8(unused)) [[unlikely]] return false;
      return string_pieces(e, base, depth, [&](ConstByteView piece) { return out->append(piece.subview(1)); });
    }
    return string_pieces(e, base, depth, [&](ConstByteView piece) { return out->append(piece); });
  }
  if (!put_header(e.tag, content, out)) [[unlikely]] return false;
  if (e.tag & kConstructed) {
    ConstByteView in = e.content;
    while (!in.empty()) {
      Ber child;
      if (!read(&in, &child) || !der_write(child, depth + 1, out)) [[unlikely]] return false;
    }
    return true;
  }
  if (e.tag == 0x01 && e.content.size() == 1) return out->put8(e.content[0] ? 0xff : 0x00);   // BOOLEAN
  return out->append(e.content);
}

// `bytes` (one element, nothing after it) in DER into `out`, which is emptied first and sized exactly, so that it never moves.
[[nodiscard]] Status to_der(ConstByteView bytes, ByteBuffer* out) {
  ConstByteView in = bytes;
  Ber e;
  if (!read(&in, &e) || !in.empty()) [[unlikely]] return Status::Malformed;
  uint64_t content = 0, whole = 0;
  if (!der_size(e, 0, &content, &whole)) [[unlikely]] return Status::Malformed;
  wipe(out->writable_view());
  out->clear();
  if (!out->reserve_more(whole)) [[unlikely]] return Status::OutOfMemory;
  if (!der_write(e, 0, out)) [[unlikely]] {
    wipe(out->writable_view());
    out->clear();
    return Status::OutOfMemory;
  }
  return Status::Ok;
}

// ---- AlgorithmIdentifier

struct Algorithm {
  ConstByteView oid;
  bool has_parameters = false;   // (NULL parameters count as none)
  Ber parameters;
};

[[nodiscard]] bool read_algorithm(ConstByteView* in, Algorithm* out) {
  Ber seq, oid;
  if (!expect(in, kSequence, &seq)) [[unlikely]] return false;
  ConstByteView body = seq.content;
  if (!expect(&body, kOid, &oid)) [[unlikely]] return false;
  out->oid = oid.content;
  out->has_parameters = false;
  if (!body.empty()) {
    if (!read(&body, &out->parameters) || !body.empty()) [[unlikely]] return false;
    if (out->parameters.tag == kNull) {
      if (!out->parameters.content.empty()) [[unlikely]] return false;
    } else {
      out->has_parameters = true;
    }
  }
  return true;
}

// The hash of an HMAC algorithm (hmacWithSHA1 ... hmacWithSHA512).
[[nodiscard]] bool hmac_hash(ConstByteView oid, HashKind* out) {
  uint8_t arc = 0;
  if (!oid_arc(oid, kOidDigestPrefix, &arc)) return false;
  switch (arc) {
    case 7: *out = HashKind::Sha1; return true;
    case 8: *out = HashKind::Sha224; return true;
    case 9: *out = HashKind::Sha256; return true;
    case 10: *out = HashKind::Sha384; return true;
    case 11: *out = HashKind::Sha512; return true;
    default: return false;   // (12, 13: SHA-512/224 and SHA-512/256)
  }
}

// The hash of a DigestInfo's digestAlgorithm.
[[nodiscard]] bool digest_hash(ConstByteView oid, HashKind* out) {
  uint8_t arc = 0;
  if (oid_is(oid, kOidSha1)) {
    *out = HashKind::Sha1;
    return true;
  }
  if (oid_arc(oid, kOidDigestPrefix, &arc) && arc == 5) {
    *out = HashKind::Md5;
    return true;
  }
  if (!oid_arc(oid, kOidSha2Prefix, &arc)) return false;
  switch (arc) {
    case 1: *out = HashKind::Sha256; return true;
    case 2: *out = HashKind::Sha384; return true;
    case 3: *out = HashKind::Sha512; return true;
    case 4: *out = HashKind::Sha224; return true;
    default: return false;
  }
}

// PBKDF2-params (RFC 8018 appendix A.2).
struct Pbkdf2Parameters {
  ConstByteView salt;
  uint64_t iterations = 0;
  bool has_key_length = false;
  uint64_t key_length = 0;
  HashKind prf = HashKind::Sha1;
};

[[nodiscard]] Status read_pbkdf2(const Algorithm& kdf, Scratch& scratch, Pbkdf2Parameters* out) {
  uint8_t arc = 0;
  if (!oid_arc(kdf.oid, kOidPkcs5Prefix, &arc) || arc != kPkcs5Pbkdf2) [[unlikely]] return Status::Unsupported;   // (scrypt and others)
  if (!kdf.has_parameters || kdf.parameters.tag != kSequence) [[unlikely]] return Status::Malformed;
  ConstByteView in = kdf.parameters.content;
  Ber salt, iterations;
  if (!read(&in, &salt)) [[unlikely]] return Status::Malformed;
  if (salt.tag == kSequence) [[unlikely]] return Status::Unsupported;   // a salt from "another source" (RFC 8018 A.2): never defined
  if ((salt.tag & ~kConstructed) != kOctetString) [[unlikely]] return Status::Malformed;
  const Status s = scratch.octets(salt, &out->salt);
  if (s != Status::Ok) [[unlikely]] return s;
  if (!read(&in, &iterations) || !number(iterations, &out->iterations) || out->iterations == 0) [[unlikely]] return Status::Malformed;
  if (out->iterations > kPkcs12MaxIterations) [[unlikely]] return Status::Unsupported;
  if (out->salt.size() > kMaxSaltSize) [[unlikely]] return Status::Unsupported;
  while (!in.empty()) {
    const ConstByteView before = in;
    Ber field;
    if (!read(&in, &field)) [[unlikely]] return Status::Malformed;
    if (field.tag == kInteger && !out->has_key_length) {
      if (!number(field, &out->key_length) || out->key_length == 0) [[unlikely]] return Status::Malformed;
      out->has_key_length = true;
    } else if (field.tag == kSequence) {
      ConstByteView alg_bytes = before;
      Algorithm prf;
      if (!read_algorithm(&alg_bytes, &prf) || !in.empty()) [[unlikely]] return Status::Malformed;
      if (!hmac_hash(prf.oid, &out->prf)) [[unlikely]] return Status::Unsupported;
    } else [[unlikely]] {
      return Status::Malformed;
    }
  }
  return Status::Ok;
}

// ---- decryption

enum class Cipher : uint8_t { Aes, Des, TripleDes, Rc2, Rc4 };

// CBC decryption in place over whole 8-byte blocks with a block cipher that has decrypt_block().
template <class C>
void cbc8_decrypt(const C& cipher, const uint8_t (&iv)[16], ByteView data) {
  uint8_t previous[8], current[8], plain[8];
  for (uint32_t i = 0; i < 8; ++i) previous[i] = iv[i];
  for (uint64_t at = 0; data.size() - at >= 8; at += 8) {
    const ByteView block = data.subview(at, 8);
    for (uint32_t i = 0; i < 8; ++i) current[i] = block[i];
    cipher.decrypt_block(current, plain);
    for (uint32_t i = 0; i < 8; ++i) {
      block[i] = plain[i] ^ previous[i];
      previous[i] = current[i];
    }
  }
  wipe(ByteView(plain));
  wipe(ByteView(current));
  wipe(ByteView(previous));
}

struct Passwords {
  ConstByteView utf8;   // PBES1, PBES2, PBMAC1
  ConstByteView bmp;    // the PKCS #12 KDF
};

// Key material from a password-based scheme, ready for the cipher.
struct Keying {
  Cipher cipher = Cipher::Aes;
  uint32_t key_size = 0, block = 0, rc2_bits = 0;
  uint8_t key[128] = {};
  uint8_t iv[16] = {};
  ~Keying() {
    wipe(ByteView(key));
    wipe(ByteView(iv));
  }
};

// RC2-CBC-Parameter's version (RFC 8018 appendix B.2.3) as an effective key length in bits.
[[nodiscard]] bool rc2_bits_of_version(uint64_t version, uint32_t* bits) {
  if (version == 160) *bits = 40;
  else if (version == 120) *bits = 64;
  else if (version == 58) *bits = 128;
  else if (version >= 256 && version <= 1024) *bits = static_cast<uint32_t>(version);
  else return false;
  return true;
}

[[nodiscard]] Status pbes2_keying(const Algorithm& algorithm, const Passwords& passwords, Scratch& scratch, Keying* k) {
  if (!algorithm.has_parameters || algorithm.parameters.tag != kSequence) [[unlikely]] return Status::Malformed;
  ConstByteView in = algorithm.parameters.content;
  Algorithm kdf, scheme;
  if (!read_algorithm(&in, &kdf) || !read_algorithm(&in, &scheme) || !in.empty()) [[unlikely]] return Status::Malformed;
  Pbkdf2Parameters pbkdf2_parameters;
  Status s = read_pbkdf2(kdf, scratch, &pbkdf2_parameters);
  if (s != Status::Ok) [[unlikely]] return s;
  // The cipher, and its IV (the scheme's parameters).
  uint8_t arc = 0;
  ConstByteView iv;
  bool variable_key = false;
  if (oid_arc(scheme.oid, kOidAesPrefix, &arc)) {
    if (arc != 2 && arc != 22 && arc != 42) [[unlikely]] return Status::Unsupported;   // ECB, OFB, CFB, GCM, CCM, the key wraps
    k->cipher = Cipher::Aes;
    k->key_size = arc == 2 ? 16 : arc == 22 ? 24 : 32;
    k->block = 16;
  } else if (oid_is(scheme.oid, kOidDesEde3Cbc)) {
    k->cipher = Cipher::TripleDes;
    k->key_size = 24;
    k->block = 8;
  } else if (oid_is(scheme.oid, kOidDesCbc)) {
    k->cipher = Cipher::Des;
    k->key_size = 8;
    k->block = 8;
  } else if (oid_is(scheme.oid, kOidRc2Cbc)) {
    k->cipher = Cipher::Rc2;
    k->block = 8;
    if (pbkdf2_parameters.has_key_length && pbkdf2_parameters.key_length > sizeof k->key) [[unlikely]] return Status::Unsupported;   // (RC2 keys: 1 to 128 bytes)
    k->key_size = pbkdf2_parameters.has_key_length ? static_cast<uint32_t>(pbkdf2_parameters.key_length) : 16;
    variable_key = true;
  } else [[unlikely]] {
    return Status::Unsupported;
  }
  if (!scheme.has_parameters) [[unlikely]] return Status::Malformed;
  Ber iv_element = scheme.parameters;
  if (k->cipher == Cipher::Rc2) {
    // RC2-CBC-Parameter ::= SEQUENCE { rc2ParameterVersion INTEGER OPTIONAL, iv OCTET STRING (SIZE(8)) }
    if (scheme.parameters.tag != kSequence) [[unlikely]] return Status::Malformed;
    ConstByteView p = scheme.parameters.content;
    Ber first;
    if (!read(&p, &first)) [[unlikely]] return Status::Malformed;
    k->rc2_bits = 32;   // (no version: 32 effective bits)
    if (first.tag == kInteger) {
      uint64_t version = 0;
      if (!number(first, &version)) [[unlikely]] return Status::Malformed;
      if (!rc2_bits_of_version(version, &k->rc2_bits)) [[unlikely]] return Status::Unsupported;
      if (!read(&p, &first)) [[unlikely]] return Status::Malformed;
    }
    if (!p.empty()) [[unlikely]] return Status::Malformed;
    iv_element = first;
  }
  if ((iv_element.tag & ~kConstructed) != kOctetString) [[unlikely]] return Status::Malformed;
  s = scratch.octets(iv_element, &iv);
  if (s != Status::Ok) [[unlikely]] return s;
  if (iv.size() != k->block) [[unlikely]] return Status::Malformed;
  if (!variable_key && pbkdf2_parameters.has_key_length && pbkdf2_parameters.key_length != k->key_size) [[unlikely]] return Status::Malformed;
  if (!pbkdf2(pbkdf2_parameters.prf, passwords.utf8, pbkdf2_parameters.salt, static_cast<uint32_t>(pbkdf2_parameters.iterations), ByteView(k->key).first(k->key_size)))
      [[unlikely]] {
    return Status::Malformed;
  }
  ByteView(k->iv).first(k->block).copy_from(iv);
  return Status::Ok;
}

// PBEParameter (PBES1) and pkcs-12PbeParams: SEQUENCE { salt OCTET STRING, iterations INTEGER }.
[[nodiscard]] Status pbe_parameters(const Algorithm& algorithm, Scratch& scratch, ConstByteView* salt, uint64_t* iterations) {
  if (!algorithm.has_parameters || algorithm.parameters.tag != kSequence) [[unlikely]] return Status::Malformed;
  ConstByteView in = algorithm.parameters.content;
  Ber salt_element, count;
  if (!read(&in, &salt_element) || (salt_element.tag & ~kConstructed) != kOctetString || !read(&in, &count) || !in.empty()) [[unlikely]] return Status::Malformed;
  const Status s = scratch.octets(salt_element, salt);
  if (s != Status::Ok) [[unlikely]] return s;
  if (!number(count, iterations) || *iterations == 0) [[unlikely]] return Status::Malformed;
  if (*iterations > kPkcs12MaxIterations || salt->size() > kMaxSaltSize) [[unlikely]] return Status::Unsupported;
  return Status::Ok;
}

[[nodiscard]] Status keying(const Algorithm& algorithm, const Passwords& passwords, allocators::IAllocator& allocator, Scratch& scratch, Keying* k) {
  uint8_t arc = 0;
  if (oid_arc(algorithm.oid, kOidPkcs5Prefix, &arc)) {
    if (arc == kPkcs5Pbes2) return pbes2_keying(algorithm, passwords, scratch, k);
    if (arc != kPkcs5Md5Des && arc != kPkcs5Md5Rc2 && arc != kPkcs5Sha1Des && arc != kPkcs5Sha1Rc2) [[unlikely]] return Status::Unsupported;   // (the MD2 schemes)
    // PBES1 (RFC 8018 section 6.1): PBKDF1 gives sixteen bytes, the DES or RC2 (64 effective bits) key and then the IV.
    ConstByteView salt;
    uint64_t iterations = 0;
    const Status s = pbe_parameters(algorithm, scratch, &salt, &iterations);
    if (s != Status::Ok) [[unlikely]] return s;
    if (salt.size() != 8) [[unlikely]] return Status::Malformed;
    const bool rc2 = arc == kPkcs5Md5Rc2 || arc == kPkcs5Sha1Rc2;
    k->cipher = rc2 ? Cipher::Rc2 : Cipher::Des;
    k->key_size = 8;
    k->block = 8;
    k->rc2_bits = 64;
    uint8_t both[16];
    const bool ok = pbkdf1(arc == kPkcs5Md5Des || arc == kPkcs5Md5Rc2 ? HashKind::Md5 : HashKind::Sha1, passwords.utf8, salt, static_cast<uint32_t>(iterations), ByteView(both));
    ByteView(k->key).first(8).copy_from(ConstByteView(both).first(8));
    ByteView(k->iv).first(8).copy_from(ConstByteView(both).subview(8, 8));
    wipe(ByteView(both));
    return ok ? Status::Ok : Status::Malformed;
  }
  if (!oid_arc(algorithm.oid, kOidPkcs12PbePrefix, &arc) || arc < 1 || arc > 6) [[unlikely]] return Status::Unsupported;
  // The PKCS #12 PBE (RFC 7292 appendix C): SHA-1, key id 1, IV id 2.
  ConstByteView salt;
  uint64_t iterations = 0;
  const Status s = pbe_parameters(algorithm, scratch, &salt, &iterations);
  if (s != Status::Ok) [[unlikely]] return s;
  switch (arc) {
    case 1: k->cipher = Cipher::Rc4; k->key_size = 16; k->block = 0; break;
    case 2: k->cipher = Cipher::Rc4; k->key_size = 5; k->block = 0; break;
    case 3: k->cipher = Cipher::TripleDes; k->key_size = 24; k->block = 8; break;
    case 4: k->cipher = Cipher::TripleDes; k->key_size = 16; k->block = 8; break;
    case 5: k->cipher = Cipher::Rc2; k->key_size = 16; k->block = 8; k->rc2_bits = 128; break;
    default: k->cipher = Cipher::Rc2; k->key_size = 5; k->block = 8; k->rc2_bits = 40; break;
  }
  if (salt.empty() && passwords.bmp.empty()) [[unlikely]] return Status::WrongPassword;   // (nothing to derive from: the other form of an empty password may do)
  const uint32_t count = static_cast<uint32_t>(iterations);
  if (!pkcs12_kdf(HashKind::Sha1, 1, passwords.bmp, salt, count, allocator, ByteView(k->key).first(k->key_size))) [[unlikely]] return Status::OutOfMemory;
  if (k->block && !pkcs12_kdf(HashKind::Sha1, 2, passwords.bmp, salt, count, allocator, ByteView(k->iv).first(k->block))) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

// Decrypts `ciphertext` with the password-based scheme `algorithm` into a buffer from `scratch`; *plain is the plaintext without its padding.
// Bad padding is WrongPassword: the caller turns it into Malformed when a MAC has already vouched for the password.
[[nodiscard]] Status decrypt(const Algorithm& algorithm, ConstByteView ciphertext, const Passwords& passwords, allocators::IAllocator& allocator, Scratch& scratch,
                             ConstByteView* plain) {
  Keying k;
  Status s = keying(algorithm, passwords, allocator, scratch, &k);
  if (s != Status::Ok) [[unlikely]] return s;
  if (k.block && (ciphertext.empty() || ciphertext.size() % k.block != 0)) [[unlikely]] return Status::Malformed;
  ByteBuffer* buffer = scratch.make(ciphertext.size());
  if (!buffer || !buffer->append(ciphertext)) [[unlikely]] return Status::OutOfMemory;
  const ByteView data = buffer->writable_view();
  const ConstByteView key = ConstByteView(k.key).first(k.key_size);
  switch (k.cipher) {
    case Cipher::Aes: {
      Aes aes;
      if (!aes.set_key(key)) [[unlikely]] return Status::Malformed;
      aes.cbc(k.iv, data, true);
      wipe_object(aes);
      break;
    }
    case Cipher::Des: {
      Des des;
      des.set_key(k.key);
      cbc8_decrypt(des, k.iv, data);
      wipe_object(des);
      break;
    }
    case Cipher::TripleDes: {
      TripleDes des;
      if (!des.set_key(key)) [[unlikely]] return Status::Malformed;
      cbc8_decrypt(des, k.iv, data);
      wipe_object(des);
      break;
    }
    case Cipher::Rc2: {
      Rc2 rc2;
      if (!rc2.set_key(key, k.rc2_bits)) [[unlikely]] return Status::Malformed;
      cbc8_decrypt(rc2, k.iv, data);
      wipe_object(rc2);
      break;
    }
    case Cipher::Rc4: {
      Rc4 rc4;
      if (!rc4.set_key(key)) [[unlikely]] return Status::Malformed;
      rc4.apply(data);
      *plain = buffer->view();   // a stream cipher: no padding
      return Status::Ok;
    }
  }
  // PKCS #7 padding (RFC 5652 section 6.3).
  const uint8_t pad = data[data.size() - 1];
  bool good = pad >= 1 && pad <= k.block;
  for (uint32_t i = 1; good && i <= pad; ++i) good = data[data.size() - i] == pad;
  if (!good) return Status::WrongPassword;
  *plain = buffer->view().first(data.size() - pad);
  return Status::Ok;
}

// ---- UTF-8 to the BMPString

// The password as PKCS #12 wants it: UTF-16, big endian, two zero bytes at the end (characters above U+FFFF as surrogate pairs). Text that
// is not UTF-8 is taken byte by byte (ISO 8859-1), as OpenSSL's OPENSSL_utf82uni does. `out` is sized once, so that it never moves.
[[nodiscard]] bool bmp_string(StringView text, ByteBuffer* out) {
  const ConstByteView in = text.bytes();
  if (in.size() > (UINT64_MAX - 2) / 2 || !out->reserve_more(in.size() * 2 + 2)) [[unlikely]] return false;   // (UTF-16 never needs more)
  bool utf8 = true;
  for (uint64_t i = 0; i < in.size();) {
    const uint8_t lead = in[i];
    const uint32_t extra = lead < 0x80 ? 0 : (lead & 0xe0) == 0xc0 ? 1 : (lead & 0xf0) == 0xe0 ? 2 : (lead & 0xf8) == 0xf0 ? 3 : 4;
    if (extra == 4 || in.size() - i <= extra) {
      utf8 = false;
      break;
    }
    uint32_t code = extra == 0 ? lead : lead & (0x3f >> extra);
    for (uint32_t k = 1; k <= extra; ++k) {
      utf8 = utf8 && (in[i + k] & 0xc0) == 0x80;
      code = (code << 6) | (in[i + k] & 0x3f);
    }
    static constexpr uint32_t kSmallest[4] = {0, 0x80, 0x800, 0x10000};
    utf8 = utf8 && code >= kSmallest[extra] && code <= 0x10ffff && (code < 0xd800 || code > 0xdfff);
    if (!utf8) break;
    if (code >= 0x10000) {
      const uint32_t v = code - 0x10000, high = 0xd800 + (v >> 10), low = 0xdc00 + (v & 0x3ff);
      const uint8_t pair[4] = {static_cast<uint8_t>(high >> 8), static_cast<uint8_t>(high), static_cast<uint8_t>(low >> 8), static_cast<uint8_t>(low)};
      if (!out->append(ConstByteView(pair))) [[unlikely]] return false;
    } else {
      const uint8_t unit[2] = {static_cast<uint8_t>(code >> 8), static_cast<uint8_t>(code)};
      if (!out->append(ConstByteView(unit))) [[unlikely]] return false;
    }
    i += extra + 1;
  }
  if (!utf8) {
    wipe(out->writable_view());
    out->clear();
    for (uint8_t b : in) {
      const uint8_t unit[2] = {0, b};
      if (!out->append(ConstByteView(unit))) [[unlikely]] return false;
    }
  }
  return out->put_zeros(2);
}

// ---- the PFX

struct Pfx {
  Ber auth_safe_content;   // the authSafe ContentInfo's [0] content: the OCTET STRING holding the AuthenticatedSafe
  bool signed_data = false;
  bool has_mac = false;
  Ber mac_data;
};

// The outer structure, without allocating: false if it is not a PFX.
[[nodiscard]] bool read_pfx(ConstByteView der, Pfx* out) {
  if (der.size() > kPkcs12MaxSize) [[unlikely]] return false;
  Ber pfx, version, auth_safe, type, content;
  if (!single(der, kSequence, &pfx)) [[unlikely]] return false;
  ConstByteView body = pfx.content;
  uint64_t v = 0;
  if (!expect(&body, kInteger, &version) || !number(version, &v) || v != 3) [[unlikely]] return false;
  if (!expect(&body, kSequence, &auth_safe)) [[unlikely]] return false;
  ConstByteView info = auth_safe.content;
  if (!expect(&info, kOid, &type) || !expect(&info, kContext0, &content) || !info.empty()) [[unlikely]] return false;
  if (oid_is(type.content, kOidSignedData)) {
    out->signed_data = true;
  } else if (oid_is(type.content, kOidData)) {
    ConstByteView inner = content.content;
    if (!read(&inner, &out->auth_safe_content) || !inner.empty() || (out->auth_safe_content.tag & ~kConstructed) != kOctetString) [[unlikely]] return false;
    if (!string_pieces(out->auth_safe_content, kOctetString, 0, [](ConstByteView) { return true; })) [[unlikely]] return false;
  } else [[unlikely]] {
    return false;
  }
  out->has_mac = false;
  if (!body.empty()) {
    if (!expect(&body, kSequence, &out->mac_data) || !body.empty()) [[unlikely]] return false;
    out->has_mac = true;
  }
  return true;
}

// Checks the MacData against the AuthenticatedSafe: Ok, WrongPassword, or why it cannot be checked.
[[nodiscard]] Status verify_mac(const Ber& mac_data, ConstByteView auth_safe, const Passwords& passwords, allocators::IAllocator& allocator, Scratch& scratch) {
  ConstByteView in = mac_data.content;
  Ber digest_info, digest_element, salt_element;
  if (!expect(&in, kSequence, &digest_info)) [[unlikely]] return Status::Malformed;
  ConstByteView di = digest_info.content;
  Algorithm algorithm;
  if (!read_algorithm(&di, &algorithm) || !read(&di, &digest_element) || (digest_element.tag & ~kConstructed) != kOctetString || !di.empty()) [[unlikely]] {
    return Status::Malformed;
  }
  if (!read(&in, &salt_element) || (salt_element.tag & ~kConstructed) != kOctetString) [[unlikely]] return Status::Malformed;
  uint64_t iterations = 1;   // DEFAULT 1
  if (!in.empty()) {
    Ber count;
    if (!read(&in, &count) || !number(count, &iterations) || iterations == 0 || !in.empty()) [[unlikely]] return Status::Malformed;
  }
  ConstByteView digest, salt;
  Status s = scratch.octets(digest_element, &digest);
  if (s != Status::Ok) [[unlikely]] return s;
  s = scratch.octets(salt_element, &salt);
  if (s != Status::Ok) [[unlikely]] return s;

  uint8_t mac[kMaxHashSize];
  uint8_t arc = 0;
  HashKind hash = HashKind::Sha1;
  if (oid_arc(algorithm.oid, kOidPkcs5Prefix, &arc) && arc == kPkcs5Pbmac1) {
    // PBMAC1 (RFC 9579): PBMAC1-params { keyDerivationFunc (PBKDF2), messageAuthScheme (an HMAC) }; the MacData's salt and count are not used.
    if (!algorithm.has_parameters || algorithm.parameters.tag != kSequence) [[unlikely]] return Status::Malformed;
    ConstByteView p = algorithm.parameters.content;
    Algorithm kdf, scheme;
    if (!read_algorithm(&p, &kdf) || !read_algorithm(&p, &scheme) || !p.empty()) [[unlikely]] return Status::Malformed;
    if (!hmac_hash(scheme.oid, &hash)) [[unlikely]] return Status::Unsupported;
    Pbkdf2Parameters parameters;
    s = read_pbkdf2(kdf, scratch, &parameters);
    if (s != Status::Ok) [[unlikely]] return s;
    const uint64_t key_length = parameters.has_key_length ? parameters.key_length : hash_size(hash);
    if (key_length > kMaxMacKey) [[unlikely]] return Status::Unsupported;
    uint8_t key[kMaxMacKey];
    const ByteView key_view = ByteView(key).first(key_length);
    if (!pbkdf2(parameters.prf, passwords.utf8, parameters.salt, static_cast<uint32_t>(parameters.iterations), key_view)) [[unlikely]] return Status::Malformed;
    hmac(hash, key_view, auth_safe, mac);
    wipe(ByteView(key));
  } else {
    if (!digest_hash(algorithm.oid, &hash)) [[unlikely]] return Status::Unsupported;
    if (algorithm.has_parameters) [[unlikely]] return Status::Malformed;   // (the hashes take none: NULL or nothing)
    if (iterations > kPkcs12MaxIterations || salt.size() > kMaxSaltSize) [[unlikely]] return Status::Unsupported;
    if (salt.empty() && passwords.bmp.empty()) [[unlikely]] return Status::WrongPassword;   // (nothing to derive from: the other form of an empty password may do)
    uint8_t key[kMaxHashSize];
    const ByteView key_view = ByteView(key).first(hash_size(hash));
    if (!pkcs12_kdf(hash, 3, passwords.bmp, salt, static_cast<uint32_t>(iterations), allocator, key_view)) [[unlikely]] return Status::OutOfMemory;
    hmac(hash, key_view, auth_safe, mac);
    wipe(ByteView(key));
  }
  if (digest.size() != hash_size(hash)) [[unlikely]] return Status::Malformed;
  const bool same = equal_constant_time(mac, digest.data(), hash_size(hash));
  wipe(ByteView(mac));
  return same ? Status::Ok : Status::WrongPassword;
}

// Does the PrivateKeyInfo (DER) belong with the certificate? Compares the public key, where the private key carries it.
bool key_matches(ConstByteView key_der, const Certificate& certificate) {
  Ber info, version, key;
  if (!single(key_der, kSequence, &info)) return false;
  ConstByteView body = info.content;
  Algorithm algorithm;
  if (!expect(&body, kInteger, &version) || !read_algorithm(&body, &algorithm) || !expect(&body, kOctetString, &key)) return false;
  if (oid_is(algorithm.oid, kOidRsaEncryption)) {
    Ber rsa, v, n, e;
    if (certificate.key_type != KeyType::Rsa || !single(key.content, kSequence, &rsa)) return false;
    ConstByteView r = rsa.content;
    return expect(&r, kInteger, &v) && expect(&r, kInteger, &n) && expect(&r, kInteger, &e) && n.content.equals(certificate.rsa_modulus) &&
           e.content.equals(certificate.rsa_exponent);
  }
  if (!oid_is(algorithm.oid, kOidEcPublicKey) || certificate.ec_point.empty()) return false;
  // ECPrivateKey (RFC 5915) { version, privateKey, [0] parameters OPTIONAL, [1] publicKey OPTIONAL }, or PKCS #8 v2's [1] publicKey.
  auto point_matches = [&](ConstByteView bits) { return !bits.empty() && bits[0] == 0 && bits.subview(1).equals(certificate.ec_point); };
  Ber ec, field;
  if (single(key.content, kSequence, &ec)) {
    ConstByteView e = ec.content;
    while (!e.empty() && read(&e, &field)) {
      Ber bits;
      if (field.tag == 0xa1 && single(field.content, kBitString, &bits) && point_matches(bits.content)) return true;
    }
  }
  while (!body.empty() && read(&body, &field))
    if (field.tag == 0x81 && point_matches(field.content)) return true;
  return false;
}

// What reading the bags builds up.
class Reader {
 public:
  Reader(allocators::IAllocator& allocator, Pkcs12Contents* out) : allocator_(allocator), scratch_(allocator), out_(out), certificate_ids_(allocator) {}

  Scratch& scratch() { return scratch_; }
  void start(const Passwords& passwords, bool mac_checked) {
    passwords_ = passwords;
    mac_checked_ = mac_checked;
    out_->clear();
    have_key_ = false;
    key_id_ = ConstByteView();
    certificate_ids_.clear();
    bags_ = 0;
  }

  // AuthenticatedSafe ::= SEQUENCE OF ContentInfo
  [[nodiscard]] Status authenticated_safe(ConstByteView bytes) {
    Ber seq;
    if (!single(bytes, kSequence, &seq)) [[unlikely]] return Status::Malformed;
    ConstByteView in = seq.content;
    while (!in.empty()) {
      Ber info, type;
      if (!expect(&in, kSequence, &info)) [[unlikely]] return Status::Malformed;
      ConstByteView body = info.content;
      if (!expect(&body, kOid, &type)) [[unlikely]] return Status::Malformed;
      Ber explicit_content, content;
      bool has_content = false;
      if (!body.empty()) {
        ConstByteView inner;
        if (!expect(&body, kContext0, &explicit_content) || !body.empty()) [[unlikely]] return Status::Malformed;
        inner = explicit_content.content;
        if (!read(&inner, &content) || !inner.empty()) [[unlikely]] return Status::Malformed;
        has_content = true;
      }
      Status s = Status::Ok;
      if (oid_is(type.content, kOidData)) {
        if (!has_content) continue;   // (no content: nothing in it)
        if ((content.tag & ~kConstructed) != kOctetString) [[unlikely]] return Status::Malformed;
        ConstByteView contents;
        s = scratch_.octets(content, &contents);
        if (s == Status::Ok) s = safe_contents(contents, 0);
      } else if (oid_is(type.content, kOidEncryptedData)) {
        if (!has_content || content.tag != kSequence) [[unlikely]] return Status::Malformed;
        s = encrypted_data(content);
      } else [[unlikely]] {
        return Status::Unsupported;   // envelopedData (public-key privacy), a signed part, or a type of content PKCS #12 does not define
      }
      if (s != Status::Ok) [[unlikely]] return s;
    }
    return Status::Ok;
  }

  // Pairs the key with its certificate once everything is read.
  void pair_key() {
    out_->key_certificate = -1;
    if (!have_key_) return;
    const uint64_t count = out_->certificates.count();
    if (!key_id_.empty()) {
      for (uint64_t i = 0; i < count && i < certificate_ids_.count(); ++i) {
        if (certificate_ids_[i].equals(key_id_)) {
          out_->key_certificate = static_cast<int32_t>(i);
          return;
        }
      }
    }
    for (uint64_t i = 0; i < count; ++i) {
      Certificate certificate;
      if (parse_certificate(out_->certificates[i]->view(), &certificate) == CertStatus::Malformed) continue;
      if (key_matches(out_->private_key.view(), certificate)) {
        out_->key_certificate = static_cast<int32_t>(i);
        return;
      }
    }
  }

 private:
  // A failure inside decrypted data: without a MAC, a wrong password is the likely cause.
  Status after_decryption(Status s) const { return s == Status::Malformed && !mac_checked_ ? Status::WrongPassword : s; }
  Status bad_padding(Status s) const { return s == Status::WrongPassword && mac_checked_ ? Status::Malformed : s; }

  // EncryptedData ::= SEQUENCE { version, EncryptedContentInfo { contentType, contentEncryptionAlgorithm, [0] IMPLICIT encryptedContent OPTIONAL },
  //                              [1] IMPLICIT unprotectedAttrs OPTIONAL }
  [[nodiscard]] Status encrypted_data(const Ber& data) {
    ConstByteView in = data.content;
    Ber version, info, type;
    uint64_t v = 0;
    if (!expect(&in, kInteger, &version) || !number(version, &v) || v > 2 || !expect(&in, kSequence, &info)) [[unlikely]] return Status::Malformed;
    if (!in.empty()) {
      Ber attributes;
      if (!read(&in, &attributes) || attributes.tag != 0xa1 || !in.empty()) [[unlikely]] return Status::Malformed;
    }
    ConstByteView body = info.content;
    Algorithm algorithm;
    if (!expect(&body, kOid, &type) || !read_algorithm(&body, &algorithm)) [[unlikely]] return Status::Malformed;
    if (!oid_is(type.content, kOidData)) [[unlikely]] return Status::Unsupported;
    if (body.empty()) [[unlikely]] return Status::Unsupported;   // the content is elsewhere (detached)
    Ber encrypted;
    if (!read(&body, &encrypted) || (encrypted.tag & ~kConstructed) != 0x80 || !body.empty()) [[unlikely]] return Status::Malformed;
    ConstByteView ciphertext, plain;
    Status s = scratch_.octets(encrypted, &ciphertext);
    if (s != Status::Ok) [[unlikely]] return s;
    s = decrypt(algorithm, ciphertext, passwords_, allocator_, scratch_, &plain);
    if (s != Status::Ok) [[unlikely]] return bad_padding(s);
    return after_decryption(safe_contents(plain, 0));
  }

  // SafeContents ::= SEQUENCE OF SafeBag { bagId, [0] EXPLICIT bagValue, bagAttributes SET OF PKCS12Attribute OPTIONAL }
  [[nodiscard]] Status safe_contents(ConstByteView bytes, uint32_t depth) {
    Ber seq;
    if (!single(bytes, kSequence, &seq)) [[unlikely]] return Status::Malformed;
    ConstByteView in = seq.content;
    while (!in.empty()) {
      Ber bag, id, value, inner;
      if (!expect(&in, kSequence, &bag)) [[unlikely]] return Status::Malformed;
      if (++bags_ > kMaxBags) [[unlikely]] return Status::Unsupported;
      ConstByteView body = bag.content;
      if (!expect(&body, kOid, &id) || !expect(&body, kContext0, &value)) [[unlikely]] return Status::Malformed;
      ConstByteView value_body = value.content;
      if (!read(&value_body, &inner) || !value_body.empty()) [[unlikely]] return Status::Malformed;
      ConstByteView local_id;
      if (!body.empty()) {
        Ber attributes;
        if (!expect(&body, kSet, &attributes) || !body.empty()) [[unlikely]] return Status::Malformed;
        const Status s = local_key_id(attributes, &local_id);
        if (s != Status::Ok) [[unlikely]] return s;
      }
      uint8_t kind = 0;
      if (!oid_arc(id.content, kOidBagPrefix, &kind)) continue;   // a bag type nobody defined: skipped
      Status s = Status::Ok;
      switch (kind) {
        case kKeyBag:
          if (have_key_) break;
          s = key(inner.whole, local_id);
          break;
        case kShroudedKeyBag:
          if (have_key_) break;
          s = shrouded_key(inner, local_id);
          break;
        case kCertBag:
          s = certificate(inner, local_id);
          break;
        case kSafeContentsBag:
          if (depth >= kMaxSafeContentsDepth) [[unlikely]] return Status::Unsupported;
          s = safe_contents(inner.whole, depth + 1);
          break;
        default:   // crlBag, secretBag
          break;
      }
      if (s != Status::Ok) [[unlikely]] return s;
    }
    return Status::Ok;
  }

  // The localKeyId attribute's value among `attributes` (SET OF SEQUENCE { attrId, attrValues SET OF ANY }); empty if there is none.
  [[nodiscard]] Status local_key_id(const Ber& attributes, ConstByteView* out) {
    ConstByteView in = attributes.content;
    while (!in.empty()) {
      Ber attribute, id, values, value;
      if (!expect(&in, kSequence, &attribute)) [[unlikely]] return Status::Malformed;
      ConstByteView body = attribute.content;
      if (!expect(&body, kOid, &id) || !expect(&body, kSet, &values) || !body.empty()) [[unlikely]] return Status::Malformed;
      if (!oid_is(id.content, kOidLocalKeyId) || !out->empty()) continue;
      ConstByteView v = values.content;
      if (!read(&v, &value) || (value.tag & ~kConstructed) != kOctetString) [[unlikely]] return Status::Malformed;
      const Status s = scratch_.octets(value, out);
      if (s != Status::Ok) [[unlikely]] return s;
    }
    return Status::Ok;
  }

  // A PrivateKeyInfo (RFC 5208): SEQUENCE { version, privateKeyAlgorithm, privateKey OCTET STRING, ... }.
  [[nodiscard]] Status key(ConstByteView bytes, ConstByteView local_id) {
    Ber info, version, octets;
    if (!single(bytes, kSequence, &info)) [[unlikely]] return Status::Malformed;
    ConstByteView body = info.content;
    Algorithm algorithm;
    uint64_t v = 0;
    if (!expect(&body, kInteger, &version) || !number(version, &v) || v > 1 || !read_algorithm(&body, &algorithm) || !read(&body, &octets) ||
        (octets.tag & ~kConstructed) != kOctetString) [[unlikely]] {
      return Status::Malformed;
    }
    const Status s = to_der(bytes, &out_->private_key);
    if (s != Status::Ok) [[unlikely]] return s;
    have_key_ = true;
    key_id_ = local_id;
    return Status::Ok;
  }

  // EncryptedPrivateKeyInfo ::= SEQUENCE { encryptionAlgorithm, encryptedData OCTET STRING }
  [[nodiscard]] Status shrouded_key(const Ber& bag, ConstByteView local_id) {
    if (bag.tag != kSequence) [[unlikely]] return Status::Malformed;
    ConstByteView in = bag.content;
    Algorithm algorithm;
    Ber encrypted;
    if (!read_algorithm(&in, &algorithm) || !read(&in, &encrypted) || (encrypted.tag & ~kConstructed) != kOctetString || !in.empty()) [[unlikely]] return Status::Malformed;
    ConstByteView ciphertext, plain;
    Status s = scratch_.octets(encrypted, &ciphertext);
    if (s != Status::Ok) [[unlikely]] return s;
    s = decrypt(algorithm, ciphertext, passwords_, allocator_, scratch_, &plain);
    if (s != Status::Ok) [[unlikely]] return bad_padding(s);
    return after_decryption(key(plain, local_id));
  }

  // CertBag ::= SEQUENCE { certId, certValue [0] EXPLICIT }: an x509Certificate's value is an OCTET STRING holding the DER certificate.
  [[nodiscard]] Status certificate(const Ber& bag, ConstByteView local_id) {
    if (bag.tag != kSequence) [[unlikely]] return Status::Malformed;
    ConstByteView in = bag.content;
    Ber id, value, octets;
    if (!expect(&in, kOid, &id) || !expect(&in, kContext0, &value) || !in.empty()) [[unlikely]] return Status::Malformed;
    if (!oid_is(id.content, kOidX509Certificate)) return Status::Ok;   // sdsiCertificate and others: skipped
    ConstByteView v = value.content;
    if (!read(&v, &octets) || (octets.tag & ~kConstructed) != kOctetString || !v.empty()) [[unlikely]] return Status::Malformed;
    ConstByteView der;
    Status s = scratch_.octets(octets, &der);
    if (s != Status::Ok) [[unlikely]] return s;
    Ber certificate;
    if (!single(der, kSequence, &certificate)) [[unlikely]] return Status::Malformed;
    UniquePointer<ByteBuffer> copy = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!copy) [[unlikely]] return Status::OutOfMemory;
    s = to_der(der, copy.get());
    if (s != Status::Ok) [[unlikely]] return s;
    if (!certificate_ids_.push_back(local_id)) [[unlikely]] return Status::OutOfMemory;
    if (!out_->certificates.push_back(util::move(copy))) [[unlikely]] return Status::OutOfMemory;
    return Status::Ok;
  }

  allocators::IAllocator& allocator_;
  Scratch scratch_;
  Pkcs12Contents* out_;
  Passwords passwords_;
  bool mac_checked_ = false;
  bool have_key_ = false;
  ConstByteView key_id_;                    // the key's localKeyId: points into the file or into scratch_
  List<ConstByteView> certificate_ids_;     // each certificate's, in the same order
  uint32_t bags_ = 0;
};

}  // namespace

const char* pkcs12_status_name(Pkcs12Status status) {
  switch (status) {
    case Pkcs12Status::Ok: return "ok";
    case Pkcs12Status::WrongPassword: return "wrong password";
    case Pkcs12Status::Malformed: return "not a PKCS #12 file, or a damaged one";
    case Pkcs12Status::Unsupported: return "an algorithm or mode of PKCS #12 that is not supported";
    case Pkcs12Status::OutOfMemory: return "out of memory";
  }
  return "?";
}

Pkcs12Contents::Pkcs12Contents(allocators::IAllocator& allocator) : private_key(allocator), certificates(allocator) {}

Pkcs12Contents::~Pkcs12Contents() { wipe(private_key.writable_view()); }

void Pkcs12Contents::clear() {
  wipe(private_key.writable_view());
  private_key.clear();
  certificates.clear();
  key_certificate = -1;
}

bool pkcs12_well_formed(ConstByteView der) {
  Pfx pfx;
  return read_pfx(der, &pfx);
}

Pkcs12Status pkcs12_parse(ConstByteView der, StringView password, allocators::IAllocator& allocator, Pkcs12Contents* out) {
  out->clear();
  Pfx pfx;
  if (!read_pfx(der, &pfx)) [[unlikely]] return Status::Malformed;
  if (pfx.signed_data) [[unlikely]] return Status::Unsupported;   // public-key integrity mode
  Reader reader(allocator, out);
  ConstByteView auth_safe;
  Status s = reader.scratch().octets(pfx.auth_safe_content, &auth_safe);
  if (s != Status::Ok) [[unlikely]] return s;

  // The passwords to try: the text's BMPString; for no text both no bytes at all and the empty BMPString (00 00), as OpenSSL does.
  static constexpr uint8_t kEmptyBmp[2] = {0, 0};
  Passwords candidates[2];
  uint32_t candidate_count = 1;
  candidates[0].utf8 = password.bytes();
  if (password.empty()) {
    candidates[1].bmp = ConstByteView(kEmptyBmp);
    candidate_count = 2;
  } else {
    ByteBuffer* bmp = reader.scratch().make(0);
    if (!bmp || !bmp_string(password, bmp)) [[unlikely]] return Status::OutOfMemory;
    candidates[0].bmp = bmp->view();
  }

  if (pfx.has_mac) {
    uint32_t chosen = candidate_count;
    for (uint32_t i = 0; i < candidate_count; ++i) {
      s = verify_mac(pfx.mac_data, auth_safe, candidates[i], allocator, reader.scratch());
      if (s == Status::Ok) {
        chosen = i;
        break;
      }
      if (s != Status::WrongPassword) [[unlikely]] return s;
    }
    if (chosen == candidate_count) return Status::WrongPassword;
    reader.start(candidates[chosen], true);
    s = reader.authenticated_safe(auth_safe);
  } else {
    for (uint32_t i = 0; i < candidate_count; ++i) {
      reader.start(candidates[i], false);
      s = reader.authenticated_safe(auth_safe);
      if (s != Status::WrongPassword) break;
    }
  }
  if (s != Status::Ok) [[unlikely]] {
    out->clear();
    return s;
  }
  reader.pair_key();
  return Status::Ok;
}

}  // namespace crypto
