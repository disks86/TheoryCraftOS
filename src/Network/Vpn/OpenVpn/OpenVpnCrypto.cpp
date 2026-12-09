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

#include "Network/Vpn/OpenVpn/OpenVpnCrypto.hpp"
#include "Crypto/X509.hpp"
#include "Utility/ByteStream.hpp"

namespace network::vpn::openvpn {

using namespace crypto;

namespace {
#include "Crypto/BlowfishTables.inc"

int hex_value(char c) {
  const uint32_t d = static_cast<uint32_t>(c - '0'), l = static_cast<uint32_t>((c | 0x20) - 'a');
  return d < 10 ? static_cast<int>(d) : l < 6 ? static_cast<int>(l + 10) : -1;
}

// The text between "-----BEGIN <label>-----" and "-----END <label>-----".
bool pem_body(StringView text, StringView begin, StringView end, StringView* body) {
  const uint64_t b = text.find(begin);
  if (b == StringView::npos) return false;
  const uint64_t e = text.find(end, b + begin.size());
  if (e == StringView::npos) [[unlikely]] return false;
  *body = text.substr(b + begin.size(), e - b - begin.size());
  return true;
}

void put32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 24), p[1] = static_cast<uint8_t>(v >> 16), p[2] = static_cast<uint8_t>(v >> 8), p[3] = static_cast<uint8_t>(v);
}
uint32_t get32(ConstByteView v, uint64_t at) {
  return static_cast<uint32_t>(v[at]) << 24 | static_cast<uint32_t>(v[at + 1]) << 16 | static_cast<uint32_t>(v[at + 2]) << 8 | v[at + 3];
}

// AES-256-CTR (a 128-bit big-endian counter from `iv`), in place.
void aes_ctr(const Aes& aes, const uint8_t iv[16], ByteView data) {
  uint8_t counter[16], stream[16];
  ByteView(counter).copy_from(ConstByteView(iv, 16));
  for (uint64_t at = 0; at < data.size(); at += 16) {
    aes.encrypt_block(counter, stream);
    const uint64_t n = data.size() - at < 16 ? data.size() - at : 16;
    for (uint64_t i = 0; i < n; ++i) data[at + i] ^= stream[i];
    for (int i = 15; i >= 0 && ++counter[i] == 0; --i) {
    }
  }
  ByteView(stream).fill(0);
}

// HMAC (RFC 2104) over data given in pieces.
class HmacStream {
 public:
  HmacStream(HashKind hash, ConstByteView key) : hash_(hash), block_(hash_block_size(hash)), inner_(hash) {
    if (key.size() > block_) crypto::hash(hash, key, key_);
    else ByteView(key_).first(key.size()).copy_from(key);
    uint8_t pad[kMaxHashBlock];
    for (uint32_t i = 0; i < block_; ++i) pad[i] = key_[i] ^ 0x36;
    inner_.update(ConstByteView(pad, block_));
    ByteView(pad).fill(0);
  }
  ~HmacStream() { ByteView(key_).fill(0); }
  void update(ConstByteView data) { inner_.update(data); }
  void finish(uint8_t* out) {
    uint8_t digest[kMaxHashSize], pad[kMaxHashBlock];
    inner_.finish(digest);
    for (uint32_t i = 0; i < block_; ++i) pad[i] = key_[i] ^ 0x5C;
    Hasher outer(hash_);
    outer.update(ConstByteView(pad, block_));
    outer.update(ConstByteView(digest, hash_size(hash_)));
    outer.finish(out);
    ByteView(pad).fill(0);
    ByteView(digest).fill(0);
  }

 private:
  HashKind hash_;
  uint32_t block_;
  uint8_t key_[kMaxHashBlock] = {};
  Hasher inner_;
};

}  // namespace

// ------------------------------------------------------------------------------------------------ key files

bool parse_static_key(StringView text, Key2* out) {
  StringView body;
  if (!pem_body(text, "-----BEGIN OpenVPN Static key V1-----", "-----END OpenVPN Static key V1-----", &body)) [[unlikely]] return false;
  uint32_t n = 0;
  int high = -1;
  for (char c : body) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    const int v = hex_value(c);
    if (v < 0 || n == kKey2Bytes) [[unlikely]] {
      out->wipe();
      return false;
    }
    if (high < 0) {
      high = v;
    } else {
      out->bytes[n++] = static_cast<uint8_t>(high << 4 | v);
      high = -1;
    }
  }
  if (n != kKey2Bytes || high >= 0) [[unlikely]] {
    out->wipe();
    return false;
  }
  return true;
}

bool parse_tls_crypt_v2_client_key(StringView text, Key2* kc, ByteBuffer* wkc) {
  StringView body;
  if (!pem_body(text, "-----BEGIN OpenVPN tls-crypt-v2 client key-----", "-----END OpenVPN tls-crypt-v2 client key-----", &body)) [[unlikely]] return false;
  uint8_t raw[kKey2Bytes + 1024 + 8];
  const int64_t n = base64_decode(body.data(), body.size(), raw, sizeof raw);
  // Kc, then WKc: tag (32), the encrypted Kc and metadata (at least 256 + the metadata type byte), its length (2), which is WKc's length
  bool ok = n > static_cast<int64_t>(kKey2Bytes + 32 + kKey2Bytes + 1 + 2) && n <= static_cast<int64_t>(kKey2Bytes + 1024);
  if (ok) {
    const uint64_t wkc_length = static_cast<uint64_t>(n) - kKey2Bytes;
    const uint32_t stated = static_cast<uint32_t>(raw[n - 2]) << 8 | raw[n - 1];
    ok = stated == wkc_length;
    if (ok) {
      ByteView(kc->bytes).copy_from(ConstByteView(raw, kKey2Bytes));
      wkc->clear();
      ok = wkc->append(ConstByteView(raw + kKey2Bytes, wkc_length));
    }
  }
  ByteView(raw).fill(0);
  if (!ok) kc->wipe();
  return ok;
}

// ------------------------------------------------------------------------------------------------ PRF

namespace {
// P_hash (RFC 2246 5) XORed into `out`: A(0) = seed, A(i) = HMAC(secret, A(i-1)), output HMAC(secret, A(i) | seed).
void p_hash_xor(HashKind hash, ConstByteView secret, ConstByteView seed, ByteView out) {
  const uint32_t size = hash_size(hash);
  uint8_t a[kMaxHashSize], piece[kMaxHashSize];
  hmac(hash, secret, seed, a);
  for (uint64_t pos = 0; pos < out.size();) {
    HmacStream h(hash, secret);
    h.update(ConstByteView(a, size));
    h.update(seed);
    h.finish(piece);
    const uint64_t take = out.size() - pos < size ? out.size() - pos : size;
    for (uint64_t i = 0; i < take; ++i) out[pos + i] ^= piece[i];
    pos += take;
    hmac(hash, secret, ConstByteView(a, size), a);
  }
  ByteView(a).fill(0);
  ByteView(piece).fill(0);
}
}  // namespace

void openvpn_prf(ConstByteView secret, StringView label, ConstByteView client_seed, ConstByteView server_seed, ConstByteView client_sid, ConstByteView server_sid,
                 ByteView out) {
  uint8_t seed[64 + 32 + 32 + 2 * kSessionIdBytes];
  ByteWriter w{ByteView(seed)};
  w.bytes(label.bytes());
  w.bytes(client_seed);
  w.bytes(server_seed);
  w.bytes(client_sid);
  w.bytes(server_sid);
  out.fill(0);
  if (!w.ok()) [[unlikely]] return;   // (the labels and seeds are OpenVPN's own: never too long)
  // the halves: S1 is the first ceil(len/2) bytes, S2 the last ceil(len/2) (they share the middle byte when the length is odd)
  const uint64_t half = (secret.size() + 1) / 2;
  p_hash_xor(HashKind::Md5, secret.first(half), w.written(), out);
  p_hash_xor(HashKind::Sha1, secret.subview(secret.size() - half), w.written(), out);
  ByteView(seed).fill(0);
}

// ------------------------------------------------------------------------------------------------ names

namespace {
struct CipherInfo {
  const char* name;
  Cipher cipher;
  uint32_t key_bytes, block;
};
constexpr CipherInfo kCiphers[] = {
    {"AES-128-GCM", Cipher::Aes128Gcm, 16, 0},       {"AES-192-GCM", Cipher::Aes192Gcm, 24, 0}, {"AES-256-GCM", Cipher::Aes256Gcm, 32, 0},
    {"CHACHA20-POLY1305", Cipher::ChaCha20Poly1305, 32, 0}, {"AES-128-CBC", Cipher::Aes128Cbc, 16, 16}, {"AES-192-CBC", Cipher::Aes192Cbc, 24, 16},
    {"AES-256-CBC", Cipher::Aes256Cbc, 32, 16},      {"BF-CBC", Cipher::BfCbc, 16, 8},
};
struct DigestInfo {
  const char* name;
  Digest digest;
  uint32_t bytes;
  HashKind hash;
};
constexpr DigestInfo kDigests[] = {
    {"none", Digest::None, 0, HashKind::Sha1},    {"MD5", Digest::Md5, 16, HashKind::Md5},          {"SHA1", Digest::Sha1, 20, HashKind::Sha1},
    {"SHA224", Digest::Sha224, 28, HashKind::Sha224}, {"SHA256", Digest::Sha256, 32, HashKind::Sha256}, {"SHA384", Digest::Sha384, 48, HashKind::Sha384},
    {"SHA512", Digest::Sha512, 64, HashKind::Sha512},
};
}  // namespace

bool parse_cipher(StringView name, Cipher* out) {
  StringView n = name.trimmed();
  // (OpenSSL's aliases)
  if (n.equals_ignore_case("BF") || n.equals_ignore_case("blowfish")) n = "BF-CBC";
  if (n.equals_ignore_case("id-aes128-GCM")) n = "AES-128-GCM";
  if (n.equals_ignore_case("id-aes192-GCM")) n = "AES-192-GCM";
  if (n.equals_ignore_case("id-aes256-GCM")) n = "AES-256-GCM";
  for (const CipherInfo& c : kCiphers)
    if (n.equals_ignore_case(c.name)) {
      *out = c.cipher;
      return true;
    }
  return false;
}

bool parse_digest(StringView name, Digest* out) {
  StringView n = name.trimmed();
  if (n.equals_ignore_case("SHA-1")) n = "SHA1";
  if (n.equals_ignore_case("SHA-224")) n = "SHA224";
  if (n.equals_ignore_case("SHA-256")) n = "SHA256";
  if (n.equals_ignore_case("SHA-384")) n = "SHA384";
  if (n.equals_ignore_case("SHA-512")) n = "SHA512";
  if (n.equals_ignore_case("[null-digest]")) n = "none";
  for (const DigestInfo& d : kDigests)
    if (n.equals_ignore_case(d.name)) {
      *out = d.digest;
      return true;
    }
  return false;
}

const char* cipher_name(Cipher cipher) { return kCiphers[static_cast<uint32_t>(cipher)].name; }
const char* digest_name(Digest digest) { return kDigests[static_cast<uint32_t>(digest)].name; }
uint32_t cipher_key_bytes(Cipher cipher) { return kCiphers[static_cast<uint32_t>(cipher)].key_bytes; }
uint32_t cipher_block_bytes(Cipher cipher) { return kCiphers[static_cast<uint32_t>(cipher)].block; }
uint32_t digest_bytes(Digest digest) { return kDigests[static_cast<uint32_t>(digest)].bytes; }
HashKind digest_hash(Digest digest) { return kDigests[static_cast<uint32_t>(digest)].hash; }

// ------------------------------------------------------------------------------------------------ Blowfish

Blowfish::~Blowfish() {
  for (uint32_t& v : p_) v = 0;
  for (auto& box : s_)
    for (uint32_t& v : box) v = 0;
}

uint32_t Blowfish::f(uint32_t x) const { return ((s_[0][x >> 24] + s_[1][(x >> 16) & 0xFF]) ^ s_[2][(x >> 8) & 0xFF]) + s_[3][x & 0xFF]; }

void Blowfish::encrypt_block(uint32_t& left, uint32_t& right) const {
  uint32_t l = left, r = right;
  for (uint32_t i = 0; i < 16; i += 2) {
    l ^= p_[i];
    r ^= f(l);
    r ^= p_[i + 1];
    l ^= f(r);
  }
  l ^= p_[16];
  r ^= p_[17];
  left = r;
  right = l;
}

void Blowfish::decrypt_block(uint32_t& left, uint32_t& right) const {
  uint32_t l = left, r = right;
  for (uint32_t i = 17; i > 1; i -= 2) {
    l ^= p_[i];
    r ^= f(l);
    r ^= p_[i - 1];
    l ^= f(r);
  }
  l ^= p_[1];
  r ^= p_[0];
  left = r;
  right = l;
}

bool Blowfish::set_key(ConstByteView key) {
  if (key.size() < 4 || key.size() > 56) [[unlikely]] return false;
  for (uint32_t b = 0; b < 4; ++b)
    for (uint32_t i = 0; i < 256; ++i) s_[b][i] = kBlowfishS[b][i];
  uint64_t k = 0;
  for (uint32_t i = 0; i < 18; ++i) {
    uint32_t word = 0;
    for (uint32_t j = 0; j < 4; ++j) {
      word = word << 8 | key[k];
      k = k + 1 == key.size() ? 0 : k + 1;
    }
    p_[i] = kBlowfishP[i] ^ word;
  }
  uint32_t l = 0, r = 0;
  for (uint32_t i = 0; i < 18; i += 2) {
    encrypt_block(l, r);
    p_[i] = l;
    p_[i + 1] = r;
  }
  for (uint32_t b = 0; b < 4; ++b)
    for (uint32_t i = 0; i < 256; i += 2) {
      encrypt_block(l, r);
      s_[b][i] = l;
      s_[b][i + 1] = r;
    }
  return true;
}

void Blowfish::cbc(const uint8_t iv[8], ByteView data, bool decrypt) const {
  uint8_t chain[8];
  ByteView(chain).copy_from(ConstByteView(iv, 8));
  for (uint64_t at = 0; at + 8 <= data.size(); at += 8) {
    ByteView block = data.subview(at, 8);
    uint8_t saved[8];
    ByteView(saved).copy_from(block);
    if (!decrypt)
      for (uint32_t i = 0; i < 8; ++i) block[i] ^= chain[i];
    uint32_t l = get32(block, 0), r = get32(block, 4);
    if (decrypt) decrypt_block(l, r);
    else encrypt_block(l, r);
    put32(block.data(), l);
    put32(block.data() + 4, r);
    if (decrypt) {
      for (uint32_t i = 0; i < 8; ++i) block[i] ^= chain[i];
      ByteView(chain).copy_from(ConstByteView(saved));
    } else {
      ByteView(chain).copy_from(ConstByteView(block));
    }
  }
}

// ------------------------------------------------------------------------------------------------ replay window

bool ReplayWindow::accept(uint32_t id) {
  if (id == 0) [[unlikely]] return false;
  if (id > highest_) {
    const uint32_t shift = id - highest_;
    seen_ = shift >= 64 ? 0 : seen_ << shift;
    seen_ |= 1;
    highest_ = id;
    return true;
  }
  const uint32_t age = highest_ - id;
  if (age >= kWindow) return false;
  const uint64_t bit = uint64_t{1} << age;
  if (seen_ & bit) return false;
  seen_ |= bit;
  return true;
}

// ------------------------------------------------------------------------------------------------ data channel

DataChannel::~DataChannel() {
  ByteView(iv_send_).fill(0);
  ByteView(iv_receive_).fill(0);
  ByteView(hmac_send_).fill(0);
  ByteView(hmac_receive_).fill(0);
}

bool DataChannel::init(const Key2& keys, Cipher cipher, Digest digest, bool client, IRandom* random) {
  ready_ = false;
  cipher_ = cipher;
  digest_ = digest;
  random_ = random;
  send_id_ = 1;
  replay_ = ReplayWindow();
  const uint32_t send_key = client ? 0 : 1, receive_key = client ? 1 : 0;
  const uint32_t key_bytes = cipher_key_bytes(cipher);
  const ConstByteView ks = keys.cipher(send_key).first(key_bytes), kr = keys.cipher(receive_key).first(key_bytes);
  bool ok = true;
  switch (cipher) {
    case Cipher::Aes128Gcm: case Cipher::Aes192Gcm: case Cipher::Aes256Gcm:
      ok = gcm_send_.set_key(ks) && gcm_receive_.set_key(kr);
      break;
    case Cipher::ChaCha20Poly1305:
      ok = chacha_send_.set_key(ks) && chacha_receive_.set_key(kr);
      break;
    case Cipher::Aes128Cbc: case Cipher::Aes192Cbc: case Cipher::Aes256Cbc:
      ok = aes_send_.set_key(ks) && aes_receive_.set_key(kr);
      break;
    case Cipher::BfCbc:
      ok = bf_send_.set_key(ks) && bf_receive_.set_key(kr);
      break;
  }
  if (!ok) [[unlikely]] return false;
  if (cipher_is_aead(cipher)) {
    // the implicit IV: the first 8 bytes of the HMAC key of the direction's key (the packet id makes up the other 4 of the nonce)
    ByteView(iv_send_).copy_from(keys.hmac(send_key).first(8));
    ByteView(iv_receive_).copy_from(keys.hmac(receive_key).first(8));
  } else {
    if (!random) [[unlikely]] return false;
    const uint32_t mac = digest_bytes(digest);
    ByteView(hmac_send_).first(mac).copy_from(keys.hmac(send_key).first(mac));
    ByteView(hmac_receive_).first(mac).copy_from(keys.hmac(receive_key).first(mac));
  }
  ready_ = true;
  return true;
}

uint32_t DataChannel::overhead(uint32_t payload) const {
  if (cipher_is_aead(cipher_)) return 4 + kAeadTagSize;
  const uint32_t block = cipher_block_bytes(cipher_);
  const uint32_t padded = (4 + payload) / block * block + block;
  return digest_bytes(digest_) + block + padded - payload;
}

uint32_t DataChannel::seal(ConstByteView header, ConstByteView payload, ByteView out) {
  if (!ready_ || send_id_ == 0) [[unlikely]] return 0;
  const uint64_t total = header.size() + payload.size() + overhead(static_cast<uint32_t>(payload.size()));
  if (total > out.size()) [[unlikely]] return 0;
  const uint32_t id = send_id_;
  out.first(header.size()).copy_from(header);
  uint64_t at = header.size();
  if (cipher_is_aead(cipher_)) {
    // [header][packet id][tag][ciphertext]; nonce = packet id | implicit IV; AAD = header (P_DATA_V2 only) | packet id
    uint8_t nonce[12];
    put32(nonce, id);
    ByteView(nonce).subview(4).copy_from(ConstByteView(iv_send_));
    put32(out.data() + at, id);
    const uint64_t aad_start = header.size() == 4 ? 0 : at;
    const ConstByteView aad = ConstByteView(out).subview(aad_start, at + 4 - aad_start);
    ByteView tag = out.subview(at + 4, kAeadTagSize);
    ByteView data = out.subview(at + 4 + kAeadTagSize, payload.size());
    data.copy_from(payload);
    uint8_t t[16];
    if (cipher_ == Cipher::ChaCha20Poly1305) chacha_send_.seal(nonce, aad, data, t);
    else gcm_send_.seal(nonce, aad, data, t);
    tag.copy_from(ConstByteView(t));
  } else {
    // [header][HMAC(IV | ciphertext)][IV][ciphertext of packet id | payload | padding]
    const uint32_t mac = digest_bytes(digest_), block = cipher_block_bytes(cipher_);
    const uint64_t iv_at = at + mac, ct_at = iv_at + block;
    const uint32_t plain = 4 + static_cast<uint32_t>(payload.size());
    const uint32_t padded = plain / block * block + block;
    if (!random_->fill(out.subview(iv_at, block))) [[unlikely]] return 0;
    ByteView ct = out.subview(ct_at, padded);
    put32(ct.data(), id);
    ct.subview(4, payload.size()).copy_from(payload);
    ct.subview(plain).fill(static_cast<uint8_t>(padded - plain));
    uint8_t iv[16];
    ByteView(iv).first(block).copy_from(ConstByteView(out).subview(iv_at, block));
    if (cipher_ == Cipher::BfCbc) bf_send_.cbc(iv, ct, false);
    else aes_send_.cbc(iv, ct, false);
    if (mac) {
      uint8_t m[kMaxHashSize];
      hmac(digest_hash(digest_), ConstByteView(hmac_send_, mac), ConstByteView(out).subview(iv_at, block + padded), m);
      out.subview(at, mac).copy_from(ConstByteView(m, mac));
    }
  }
  ++send_id_;
  return static_cast<uint32_t>(total);
}

bool DataChannel::open(ConstByteView packet, uint32_t header_length, ByteView out, uint32_t* length) {
  if (!ready_ || packet.size() < header_length) [[unlikely]] return false;
  uint32_t id = 0;
  if (cipher_is_aead(cipher_)) {
    if (packet.size() < header_length + 4 + kAeadTagSize) [[unlikely]] return false;
    const uint64_t n = packet.size() - header_length - 4 - kAeadTagSize;
    if (n > out.size()) [[unlikely]] return false;
    id = get32(packet, header_length);
    uint8_t nonce[12];
    put32(nonce, id);
    ByteView(nonce).subview(4).copy_from(ConstByteView(iv_receive_));
    const uint64_t aad_start = header_length == 4 ? 0 : header_length;
    const ConstByteView aad = packet.subview(aad_start, header_length + 4 - aad_start);
    uint8_t tag[16];
    ByteView(tag).copy_from(packet.subview(header_length + 4, kAeadTagSize));
    ByteView data = out.first(n);
    data.copy_from(packet.subview(header_length + 4 + kAeadTagSize));
    const bool ok = cipher_ == Cipher::ChaCha20Poly1305 ? chacha_receive_.open(nonce, aad, data, tag) : gcm_receive_.open(nonce, aad, data, tag);
    if (!ok) [[unlikely]] return false;
    if (!replay_.accept(id)) [[unlikely]] return false;
    *length = static_cast<uint32_t>(n);
    return true;
  }
  const uint32_t mac = digest_bytes(digest_), block = cipher_block_bytes(cipher_);
  if (packet.size() < header_length + mac + block + block) [[unlikely]] return false;
  const ConstByteView signed_part = packet.subview(header_length + mac);
  if (mac) {
    uint8_t m[kMaxHashSize];
    hmac(digest_hash(digest_), ConstByteView(hmac_receive_, mac), signed_part, m);
    if (!equal_constant_time(m, packet.data() + header_length, mac)) [[unlikely]] return false;
  }
  const ConstByteView ct = signed_part.subview(block);
  if (ct.size() % block || ct.size() > out.size()) [[unlikely]] return false;
  uint8_t iv[16];
  ByteView(iv).first(block).copy_from(signed_part.first(block));
  ByteView data = out.first(ct.size());
  data.copy_from(ct);
  if (cipher_ == Cipher::BfCbc) bf_receive_.cbc(iv, data, true);
  else aes_receive_.cbc(iv, data, true);
  const uint8_t pad = data[data.size() - 1];
  if (pad == 0 || pad > block || data.size() < 4u + pad) [[unlikely]] return false;
  for (uint32_t i = 0; i < pad; ++i)
    if (data[data.size() - 1 - i] != pad) [[unlikely]] return false;
  id = get32(data, 0);
  if (!replay_.accept(id)) [[unlikely]] return false;
  const uint64_t n = data.size() - pad - 4;
  for (uint64_t i = 0; i < n; ++i) out[i] = out[i + 4];   // (the payload to the front: it follows the packet id)
  *length = static_cast<uint32_t>(n);
  return true;
}

// ------------------------------------------------------------------------------------------------ control channel wrapping

ControlWrap::~ControlWrap() {
  ByteView(hmac_send_).fill(0);
  ByteView(hmac_receive_).fill(0);
  ByteView(wkc_bytes_).fill(0);
}

bool ControlWrap::init(TlsWrap mode, const Key2* keys, int key_direction, Digest digest, ConstByteView wkc, bool client) {
  mode_ = mode;
  digest_ = digest;
  send_id_ = 0;
  replay_time_ = 0;
  replay_ = ReplayWindow();
  wkc_length_ = 0;
  if (mode == TlsWrap::None) return true;
  if (!keys) [[unlikely]] return false;
  if (mode == TlsWrap::TlsAuth) {
    const uint32_t mac = digest_bytes(digest);
    if (mac == 0) [[unlikely]] return false;
    // NORMAL (direction 0): send with key 0, receive with key 1; INVERSE (1): the other way; bidirectional: key 0 both ways
    const uint32_t send = key_direction == 1 ? 1 : 0, receive = key_direction == 0 ? 1 : 0;
    ByteView(hmac_send_).first(mac).copy_from(keys->hmac(send).first(mac));
    ByteView(hmac_receive_).first(mac).copy_from(keys->hmac(receive).first(mac));
    return true;
  }
  // tls-crypt: the client sends with key 1 and receives with key 0
  const uint32_t send = client ? 1 : 0, receive = client ? 0 : 1;
  digest_ = Digest::Sha256;
  ByteView(hmac_send_).first(32).copy_from(keys->hmac(send).first(32));
  ByteView(hmac_receive_).first(32).copy_from(keys->hmac(receive).first(32));
  if (!ctr_send_.set_key(keys->cipher(send).first(32)) || !ctr_receive_.set_key(keys->cipher(receive).first(32))) [[unlikely]] return false;
  if (mode == TlsWrap::TlsCryptV2) {
    if (wkc.empty() || wkc.size() > sizeof wkc_bytes_) [[unlikely]] return false;
    ByteView(wkc_bytes_).first(wkc.size()).copy_from(wkc);
    wkc_length_ = static_cast<uint32_t>(wkc.size());
  }
  return true;
}

uint32_t ControlWrap::overhead() const {
  switch (mode_) {
    case TlsWrap::None: return 0;
    case TlsWrap::TlsAuth: return digest_bytes(digest_) + 8;
    case TlsWrap::TlsCrypt: case TlsWrap::TlsCryptV2: return 8 + 32;
  }
  return 0;
}

bool ControlWrap::wrap(uint8_t op, ConstByteView sid, ConstByteView rest, uint32_t now_seconds, ByteBuffer* out) {
  if (sid.size() != kSessionIdBytes) [[unlikely]] return false;
  bool ok = out->put8(op) && out->append(sid);
  if (mode_ == TlsWrap::None) return ok && out->append(rest);
  if (send_id_ == 0xFFFFFFFFu) [[unlikely]] return false;   // (a new session long before: OpenVPN's ids never wrap)
  ++send_id_;
  uint8_t pid[8];
  put32(pid, send_id_);
  put32(pid + 4, now_seconds);
  if (mode_ == TlsWrap::TlsAuth) {
    // [op][sid][HMAC][pid][time][rest], the HMAC over pid | time | op | sid | rest
    const uint32_t mac = digest_bytes(digest_);
    uint8_t m[kMaxHashSize];
    HmacStream h(digest_hash(digest_), ConstByteView(hmac_send_, mac));
    h.update(ConstByteView(pid));
    h.update(ConstByteView(&op, 1));
    h.update(sid);
    h.update(rest);
    h.finish(m);
    return ok && out->append(ConstByteView(m, mac)) && out->append(ConstByteView(pid)) && out->append(rest);
  }
  // tls-crypt: [op][sid][pid][time][tag][AES-256-CTR(rest)], tag = HMAC-SHA256(op | sid | pid | time | rest), IV = tag's first 16 bytes
  uint8_t tag[32];
  HmacStream h(HashKind::Sha256, ConstByteView(hmac_send_, 32));
  h.update(ConstByteView(&op, 1));
  h.update(sid);
  h.update(ConstByteView(pid));
  h.update(rest);
  h.finish(tag);
  ok = ok && out->append(ConstByteView(pid)) && out->append(ConstByteView(tag));
  const uint64_t ct_at = out->size();
  ok = ok && out->append(rest);
  if (!ok) [[unlikely]] return false;
  aes_ctr(ctr_send_, tag, out->writable_view().subview(ct_at));
  if (mode_ == TlsWrap::TlsCryptV2 && (op >> 3) == 10) ok = out->append(ConstByteView(wkc_bytes_, wkc_length_));   // P_CONTROL_HARD_RESET_CLIENT_V3
  return ok;
}

bool ControlWrap::replay_ok(uint32_t id, uint32_t time) {
  if (time > replay_time_) {   // a newer time: the window starts again (OpenVPN's long-form packet ids)
    ReplayWindow fresh;
    if (!fresh.accept(id)) [[unlikely]] return false;
    replay_ = fresh;
    replay_time_ = time;
    return true;
  }
  if (time < replay_time_) [[unlikely]] return false;
  return replay_.accept(id);
}

bool ControlWrap::unwrap(ConstByteView packet, uint8_t* op, uint8_t sid[kSessionIdBytes], ByteBuffer* rest) {
  rest->clear();
  if (packet.size() < 1 + kSessionIdBytes + overhead()) [[unlikely]] return false;
  *op = packet[0];
  for (uint32_t i = 0; i < kSessionIdBytes; ++i) sid[i] = packet[1 + i];
  if (mode_ == TlsWrap::None) return rest->append(packet.subview(1 + kSessionIdBytes));
  if (mode_ == TlsWrap::TlsAuth) {
    const uint32_t mac = digest_bytes(digest_);
    const ConstByteView received = packet.subview(1 + kSessionIdBytes, mac);
    const ConstByteView pid = packet.subview(1 + kSessionIdBytes + mac, 8);
    const ConstByteView body = packet.subview(1 + kSessionIdBytes + mac + 8);
    uint8_t m[kMaxHashSize];
    HmacStream h(digest_hash(digest_), ConstByteView(hmac_receive_, mac));
    h.update(pid);
    h.update(packet.first(1 + kSessionIdBytes));
    h.update(body);
    h.finish(m);
    if (!equal_constant_time(m, received.data(), mac)) [[unlikely]] return false;
    if (!replay_ok(get32(pid, 0), get32(pid, 4))) [[unlikely]] return false;
    return rest->append(body);
  }
  const ConstByteView header = packet.first(1 + kSessionIdBytes + 8);
  const ConstByteView tag = packet.subview(1 + kSessionIdBytes + 8, 32);
  if (!rest->append(packet.subview(1 + kSessionIdBytes + 8 + 32))) [[unlikely]] return false;
  uint8_t iv[16];
  ByteView(iv).copy_from(tag.first(16));
  aes_ctr(ctr_receive_, iv, rest->writable_view());
  uint8_t m[32];
  HmacStream h(HashKind::Sha256, ConstByteView(hmac_receive_, 32));
  h.update(header);
  h.update(rest->view());
  h.finish(m);
  if (!equal_constant_time(m, tag.data(), 32)) [[unlikely]] {
    rest->writable_view().fill(0);
    rest->clear();
    return false;
  }
  if (!replay_ok(get32(header, 1 + kSessionIdBytes), get32(header, 1 + kSessionIdBytes + 4))) [[unlikely]] {
    rest->clear();
    return false;
  }
  return true;
}

}  // namespace network::vpn::openvpn
