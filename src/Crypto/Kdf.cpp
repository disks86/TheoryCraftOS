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

#include "Crypto/Kdf.hpp"
#include "Utility/AllocatedView.hpp"

namespace crypto {

namespace {

void wipe(ByteView bytes) {
  volatile uint8_t* p = bytes.data();
  for (uint64_t i = 0; i < bytes.size(); ++i) p[i] = 0;
}
// Zeroes an object that held key material. The one place an object is looked at as bytes: T is trivially copyable (plain integers and
// arrays of them), so every byte of it may be written.
template <class T>
void wipe_object(T& object) {
  static_assert(__is_trivially_copyable(T));
  wipe(ByteView(reinterpret_cast<uint8_t*>(&object), sizeof object));
}

// Memory from an allocator that is overwritten and given back when it goes.
template <class T>
struct Scratch {
  Scratch(allocators::IAllocator& a, uint64_t count, uint64_t alignment = alignof(T)) : allocator(a), view(allocate_view<T>(a, count, alignment)) {}
  ~Scratch() {
    volatile T* p = view.data();
    for (uint64_t i = 0; i < view.size(); ++i) p[i] = 0;
    release_view(allocator, view);
  }
  Scratch(const Scratch&) = delete;
  Scratch& operator=(const Scratch&) = delete;
  allocators::IAllocator& allocator;
  ArrayView<T> view;
};

// HMAC with the two key blocks hashed once: every further MAC costs two compressions instead of four.
struct HmacKey {
  HmacKey(HashKind kind, ConstByteView key) : inner(kind), outer(kind), size(hash_size(kind)) {
    const uint32_t block = hash_block_size(kind);
    uint8_t k[kMaxHashBlock] = {0}, pad[kMaxHashBlock];
    if (key.size() > block) hash(kind, key, k);
    else ByteView(k, key.size()).copy_from(key);
    for (uint32_t i = 0; i < block; ++i) pad[i] = k[i] ^ 0x36;
    inner.update(ConstByteView(pad, block));
    for (uint32_t i = 0; i < block; ++i) pad[i] = k[i] ^ 0x5C;
    outer.update(ConstByteView(pad, block));
    wipe(ByteView(k, sizeof k));
    wipe(ByteView(pad, sizeof pad));
  }
  ~HmacKey() {
    wipe_object(inner);   // (a Hasher is plain integers and bytes)
    wipe_object(outer);
  }
  void mac(ConstByteView a, ConstByteView b, uint8_t* out) const {
    Hasher h = inner;
    h.update(a);
    h.update(b);
    uint8_t digest[kMaxHashSize];
    h.finish(digest);
    Hasher o = outer;
    o.update(ConstByteView(digest, size));
    o.finish(out);
  }
  Hasher inner, outer;
  uint32_t size;
};

uint32_t load_le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
void store_le32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}
uint64_t load_le64(const uint8_t* p) { return uint64_t{load_le32(p)} | (uint64_t{load_le32(p + 4)} << 32); }
void store_le64(uint8_t* p, uint64_t v) {
  store_le32(p, static_cast<uint32_t>(v));
  store_le32(p + 4, static_cast<uint32_t>(v >> 32));
}
constexpr uint32_t rotl32(uint32_t v, uint32_t n) { return (v << n) | (v >> (32 - n)); }
constexpr uint64_t rotr64(uint64_t v, uint32_t n) { return (v >> n) | (v << (64 - n)); }

}  // namespace

bool pbkdf2(HashKind kind, ConstByteView password, ConstByteView salt, uint32_t iterations, ByteView out) {
  if (iterations == 0 || out.empty()) [[unlikely]] return false;
  const uint32_t size = hash_size(kind);
  if ((out.size() + size - 1) / size > 0xFFFFFFFFull) [[unlikely]] return false;   // (RFC 8018: at most 2^32 - 1 blocks)
  const HmacKey key(kind, password);
  uint8_t u[kMaxHashSize], t[kMaxHashSize];
  uint32_t index = 1;
  for (uint64_t done = 0; done < out.size(); ++index) {
    const uint8_t counter[4] = {static_cast<uint8_t>(index >> 24), static_cast<uint8_t>(index >> 16), static_cast<uint8_t>(index >> 8), static_cast<uint8_t>(index)};
    key.mac(salt, ConstByteView(counter, 4), u);
    for (uint32_t i = 0; i < size; ++i) t[i] = u[i];
    for (uint32_t round = 1; round < iterations; ++round) {
      key.mac(ConstByteView(u, size), ConstByteView(), u);
      for (uint32_t i = 0; i < size; ++i) t[i] ^= u[i];
    }
    const uint64_t take = out.size() - done < size ? out.size() - done : size;
    out.subview(done, take).copy_from(ConstByteView(t, take));
    done += take;
  }
  wipe(ByteView(u, sizeof u));
  wipe(ByteView(t, sizeof t));
  return true;
}

bool pbkdf1(HashKind kind, ConstByteView password, ConstByteView salt, uint32_t iterations, ByteView out) {
  const uint32_t size = hash_size(kind);
  if (iterations == 0 || out.empty() || out.size() > size) [[unlikely]] return false;
  uint8_t digest[kMaxHashSize];
  Hasher h(kind);
  h.update(password);
  h.update(salt);
  h.finish(digest);
  for (uint32_t round = 1; round < iterations; ++round) {
    h.update(ConstByteView(digest, size));
    h.finish(digest);
  }
  out.copy_from(ConstByteView(digest, out.size()));
  wipe(ByteView(digest, sizeof digest));
  return true;
}

bool evp_bytes_to_key(HashKind kind, ConstByteView password, ConstByteView salt, uint32_t count, ByteView out) {
  if (count == 0 || out.empty()) [[unlikely]] return false;
  const uint32_t size = hash_size(kind);
  uint8_t digest[kMaxHashSize];
  Hasher h(kind);
  bool first = true;
  for (uint64_t done = 0; done < out.size();) {
    if (!first) h.update(ConstByteView(digest, size));
    first = false;
    h.update(password);
    h.update(salt);
    h.finish(digest);
    for (uint32_t round = 1; round < count; ++round) {
      h.update(ConstByteView(digest, size));
      h.finish(digest);
    }
    const uint64_t take = out.size() - done < size ? out.size() - done : size;
    out.subview(done, take).copy_from(ConstByteView(digest, take));
    done += take;
  }
  wipe(ByteView(digest, sizeof digest));
  return true;
}

bool pkcs12_kdf(HashKind kind, uint8_t id, ConstByteView password, ConstByteView salt, uint32_t iterations, allocators::IAllocator& allocator, ByteView out) {
  if (iterations == 0 || out.empty()) [[unlikely]] return false;
  const uint32_t u = hash_size(kind), v = hash_block_size(kind);
  if (salt.size() > (uint64_t{1} << 20) || password.size() > (uint64_t{1} << 20)) [[unlikely]] return false;
  // I = S || P: the salt and the password, each repeated to fill a whole number of blocks (none for an empty one).
  const uint64_t s_size = (salt.size() + v - 1) / v * v, p_size = (password.size() + v - 1) / v * v;
  if (s_size + p_size == 0) [[unlikely]] return false;
  Scratch<uint8_t> scratch(allocator, s_size + p_size);
  if (scratch.view.empty()) [[unlikely]] return false;
  ByteView input = scratch.view;
  for (uint64_t i = 0; i < s_size; ++i) input[i] = salt[i % salt.size()];
  for (uint64_t i = 0; i < p_size; ++i) input[s_size + i] = password[i % password.size()];
  uint8_t diversifier[kMaxHashBlock], a[kMaxHashSize], b[kMaxHashBlock];
  for (uint32_t i = 0; i < v; ++i) diversifier[i] = id;
  Hasher h(kind);
  for (uint64_t done = 0;;) {
    h.update(ConstByteView(diversifier, v));
    h.update(input);
    h.finish(a);
    for (uint32_t round = 1; round < iterations; ++round) {
      h.update(ConstByteView(a, u));
      h.finish(a);
    }
    const uint64_t take = out.size() - done < u ? out.size() - done : u;
    out.subview(done, take).copy_from(ConstByteView(a, take));
    done += take;
    if (done == out.size()) break;
    // Every block of I becomes (block + B + 1) mod 2^(8 v), with B the hash repeated to a block.
    for (uint32_t i = 0; i < v; ++i) b[i] = a[i % u];
    for (uint64_t block = 0; block < input.size(); block += v) {
      uint32_t carry = 1;
      for (uint32_t i = v; i-- > 0;) {
        carry += uint32_t{input[block + i]} + b[i];
        input[block + i] = static_cast<uint8_t>(carry);
        carry >>= 8;
      }
    }
  }
  wipe(ByteView(a, sizeof a));
  wipe(ByteView(b, sizeof b));
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------- scrypt

namespace {

// The Salsa20/8 core on sixteen words (RFC 7914 section 3).
void salsa20_8(uint32_t b[16]) {
  uint32_t x[16];
  for (uint32_t i = 0; i < 16; ++i) x[i] = b[i];
  for (uint32_t round = 0; round < 8; round += 2) {
    x[4] ^= rotl32(x[0] + x[12], 7);    x[8] ^= rotl32(x[4] + x[0], 9);     x[12] ^= rotl32(x[8] + x[4], 13);   x[0] ^= rotl32(x[12] + x[8], 18);
    x[9] ^= rotl32(x[5] + x[1], 7);     x[13] ^= rotl32(x[9] + x[5], 9);    x[1] ^= rotl32(x[13] + x[9], 13);   x[5] ^= rotl32(x[1] + x[13], 18);
    x[14] ^= rotl32(x[10] + x[6], 7);   x[2] ^= rotl32(x[14] + x[10], 9);   x[6] ^= rotl32(x[2] + x[14], 13);   x[10] ^= rotl32(x[6] + x[2], 18);
    x[3] ^= rotl32(x[15] + x[11], 7);   x[7] ^= rotl32(x[3] + x[15], 9);    x[11] ^= rotl32(x[7] + x[3], 13);   x[15] ^= rotl32(x[11] + x[7], 18);
    x[1] ^= rotl32(x[0] + x[3], 7);     x[2] ^= rotl32(x[1] + x[0], 9);     x[3] ^= rotl32(x[2] + x[1], 13);    x[0] ^= rotl32(x[3] + x[2], 18);
    x[6] ^= rotl32(x[5] + x[4], 7);     x[7] ^= rotl32(x[6] + x[5], 9);     x[4] ^= rotl32(x[7] + x[6], 13);    x[5] ^= rotl32(x[4] + x[7], 18);
    x[11] ^= rotl32(x[10] + x[9], 7);   x[8] ^= rotl32(x[11] + x[10], 9);   x[9] ^= rotl32(x[8] + x[11], 13);   x[10] ^= rotl32(x[9] + x[8], 18);
    x[12] ^= rotl32(x[15] + x[14], 7);  x[13] ^= rotl32(x[12] + x[15], 9);  x[14] ^= rotl32(x[13] + x[12], 13); x[15] ^= rotl32(x[14] + x[13], 18);
  }
  for (uint32_t i = 0; i < 16; ++i) b[i] += x[i];
}

// scryptBlockMix: `in` and `out` are 2 r blocks of sixteen words each (not the same memory).
void block_mix(ArrayView<const uint32_t> in, ArrayView<uint32_t> out, uint32_t r) {
  uint32_t x[16];
  const ArrayView<const uint32_t> last = in.subview((2 * uint64_t{r} - 1) * 16, 16);
  for (uint32_t i = 0; i < 16; ++i) x[i] = last[i];
  for (uint64_t i = 0; i < 2 * uint64_t{r}; ++i) {
    const ArrayView<const uint32_t> block = in.subview(i * 16, 16);
    for (uint32_t k = 0; k < 16; ++k) x[k] ^= block[k];
    salsa20_8(x);
    // Even blocks go to the first half, odd ones to the second.
    const ArrayView<uint32_t> to = out.subview((i / 2 + (i & 1) * r) * 16, 16);
    for (uint32_t k = 0; k < 16; ++k) to[k] = x[k];
  }
}

}  // namespace

bool scrypt(ConstByteView password, ConstByteView salt, uint64_t n, uint32_t r, uint32_t p, allocators::IAllocator& allocator, ByteView out) {
  if (out.empty() || n < 2 || (n & (n - 1)) != 0 || r == 0 || p == 0) [[unlikely]] return false;
  // RFC 7914: p <= (2^32 - 1) * 32 / (128 r), and n < 2^(128 r / 8). The memory limit is the tighter one in practice.
  const uint64_t block_bytes = 128 * uint64_t{r};
  if (block_bytes > kScryptMaxMemory || n > kScryptMaxMemory / block_bytes || p > kScryptMaxMemory / block_bytes) [[unlikely]] return false;
  if (block_bytes * (n + p + 2) > kScryptMaxMemory) [[unlikely]] return false;
  if (r < 2 && n >= (uint64_t{1} << (16 * r))) [[unlikely]] return false;
  const uint64_t block_words = 32 * uint64_t{r};
  Scratch<uint8_t> b(allocator, block_bytes * p);
  Scratch<uint32_t> v(allocator, block_words * n), xy(allocator, block_words * 2);
  if (b.view.empty() || v.view.empty() || xy.view.empty()) [[unlikely]] return false;
  if (!pbkdf2(HashKind::Sha256, password, salt, 1, b.view)) [[unlikely]] return false;
  const ArrayView<uint32_t> x = xy.view.first(block_words), y = xy.view.subview(block_words);
  for (uint32_t lane = 0; lane < p; ++lane) {
    const ByteView chunk = b.view.subview(lane * block_bytes, block_bytes);
    for (uint64_t i = 0; i < block_words; ++i) x[i] = load_le32(chunk.subview(i * 4, 4).data());
    // scryptROMix: fill V with successive mixes, then walk it in an order the data decides.
    for (uint64_t i = 0; i < n; i += 2) {
      v.view.subview(i * block_words, block_words).copy_from(ArrayView<const uint32_t>(x));
      block_mix(x, y, r);
      v.view.subview((i + 1) * block_words, block_words).copy_from(ArrayView<const uint32_t>(y));
      block_mix(y, x, r);
    }
    for (uint64_t i = 0; i < n; i += 2) {
      uint64_t j = (uint64_t{x[(2 * uint64_t{r} - 1) * 16]} | (uint64_t{x[(2 * uint64_t{r} - 1) * 16 + 1]} << 32)) & (n - 1);
      ArrayView<const uint32_t> from = v.view.subview(j * block_words, block_words);
      for (uint64_t k = 0; k < block_words; ++k) x[k] ^= from[k];
      block_mix(x, y, r);
      j = (uint64_t{y[(2 * uint64_t{r} - 1) * 16]} | (uint64_t{y[(2 * uint64_t{r} - 1) * 16 + 1]} << 32)) & (n - 1);
      from = v.view.subview(j * block_words, block_words);
      for (uint64_t k = 0; k < block_words; ++k) y[k] ^= from[k];
      block_mix(y, x, r);
    }
    for (uint64_t i = 0; i < block_words; ++i) store_le32(chunk.subview(i * 4, 4).data(), x[i]);
  }
  return pbkdf2(HashKind::Sha256, password, b.view, 1, out);
}

// ------------------------------------------------------------------------------------------------------------------------------ BLAKE2b

namespace {

constexpr uint64_t kBlake2bIv[8] = {0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
                                    0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull};
constexpr uint8_t kBlake2bSigma[12][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4}, {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}, {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}, {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5}, {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3}};

}  // namespace

Blake2b::Blake2b(uint32_t digest_size, ConstByteView key) {
  digest_size_ = digest_size == 0 ? 1 : digest_size > 64 ? 64 : digest_size;
  const uint64_t key_size = key.size() > 64 ? 64 : key.size();
  for (uint32_t i = 0; i < 8; ++i) h_[i] = kBlake2bIv[i];
  h_[0] ^= 0x01010000ull ^ (key_size << 8) ^ digest_size_;
  for (uint8_t& b : buffer_) b = 0;
  if (key_size) {
    ByteView(buffer_, key_size).copy_from(key.first(key_size));
    buffered_ = 128;   // (the key is a first block of its own)
  }
}

void Blake2b::compress(const uint8_t* block, bool last) {
  uint64_t m[16], v[16];
  for (uint32_t i = 0; i < 16; ++i) m[i] = load_le64(block + 8 * i);
  for (uint32_t i = 0; i < 8; ++i) {
    v[i] = h_[i];
    v[i + 8] = kBlake2bIv[i];
  }
  v[12] ^= total_low_;
  v[13] ^= total_high_;
  v[14] ^= 0 - uint64_t{last};
  const auto g = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint64_t x, uint64_t y) {
    v[a] = v[a] + v[b] + x;
    v[d] = rotr64(v[d] ^ v[a], 32);
    v[c] = v[c] + v[d];
    v[b] = rotr64(v[b] ^ v[c], 24);
    v[a] = v[a] + v[b] + y;
    v[d] = rotr64(v[d] ^ v[a], 16);
    v[c] = v[c] + v[d];
    v[b] = rotr64(v[b] ^ v[c], 63);
  };
  for (const auto& s : kBlake2bSigma) {
    g(0, 4, 8, 12, m[s[0]], m[s[1]]);
    g(1, 5, 9, 13, m[s[2]], m[s[3]]);
    g(2, 6, 10, 14, m[s[4]], m[s[5]]);
    g(3, 7, 11, 15, m[s[6]], m[s[7]]);
    g(0, 5, 10, 15, m[s[8]], m[s[9]]);
    g(1, 6, 11, 12, m[s[10]], m[s[11]]);
    g(2, 7, 8, 13, m[s[12]], m[s[13]]);
    g(3, 4, 9, 14, m[s[14]], m[s[15]]);
  }
  for (uint32_t i = 0; i < 8; ++i) h_[i] ^= v[i] ^ v[i + 8];
}

void Blake2b::update(ConstByteView data) {
  for (uint64_t at = 0; at < data.size();) {
    // A full buffer is compressed only when more data follows: the last block is finish()'s.
    if (buffered_ == 128) {
      total_low_ += 128;
      total_high_ += total_low_ < 128;
      compress(buffer_, false);
      buffered_ = 0;
    }
    const uint64_t take = data.size() - at < 128 - buffered_ ? data.size() - at : 128 - buffered_;
    ByteView(buffer_, 128).subview(buffered_, take).copy_from(data.subview(at, take));
    buffered_ += static_cast<uint32_t>(take);
    at += take;
  }
}

void Blake2b::finish(uint8_t* out) {
  total_low_ += buffered_;
  total_high_ += total_low_ < buffered_;
  for (uint32_t i = buffered_; i < 128; ++i) buffer_[i] = 0;
  compress(buffer_, true);
  uint8_t all[64];
  for (uint32_t i = 0; i < 8; ++i) store_le64(all + 8 * i, h_[i]);
  ByteView(out, digest_size_).copy_from(ConstByteView(all, digest_size_));
  wipe(ByteView(all, sizeof all));
  wipe(ByteView(buffer_, sizeof buffer_));
}

void blake2b(uint32_t digest_size, ConstByteView key, ConstByteView data, uint8_t* out) {
  Blake2b h(digest_size, key);
  h.update(data);
  h.finish(out);
}

// ------------------------------------------------------------------------------------------------------------------------------- Argon2

namespace {

constexpr uint32_t kArgonBlockWords = 128, kArgonBlockBytes = 1024, kArgonVersion = 0x13, kArgonSlices = 4;

void blake_le32(Blake2b& h, uint32_t v) {
  uint8_t b[4];
  store_le32(b, v);
  h.update(ConstByteView(b, 4));
}

// H' (RFC 9106 section 3.3): a hash of any length made of BLAKE2b, over `a` then `b`.
void argon_hash(ConstByteView a, ConstByteView b, ByteView out) {
  const uint32_t size = static_cast<uint32_t>(out.size());
  if (size <= 64) {
    Blake2b h(size);
    blake_le32(h, size);
    h.update(a);
    h.update(b);
    h.finish(out.data());
    return;
  }
  uint8_t v[64];
  {
    Blake2b h(64);
    blake_le32(h, size);
    h.update(a);
    h.update(b);
    h.finish(v);
  }
  uint64_t done = 0;
  out.subview(0, 32).copy_from(ConstByteView(v, 32));
  done = 32;
  while (out.size() - done > 64) {
    blake2b(64, ConstByteView(), ConstByteView(v, 64), v);
    out.subview(done, 32).copy_from(ConstByteView(v, 32));
    done += 32;
  }
  const uint32_t last = static_cast<uint32_t>(out.size() - done);
  uint8_t tail[64];
  blake2b(last, ConstByteView(), ConstByteView(v, 64), tail);
  out.subview(done, last).copy_from(ConstByteView(tail, last));
  wipe(ByteView(v, sizeof v));
  wipe(ByteView(tail, sizeof tail));
}

// BLAKE2b's round function with its additions replaced by a + b + 2 lo(a) lo(b) (section 3.6), on sixteen words.
[[gnu::always_inline]] inline void argon_gb(uint64_t& a, uint64_t& b, uint64_t& c, uint64_t& d) {
  a = a + b + 2 * uint64_t{static_cast<uint32_t>(a)} * static_cast<uint32_t>(b);
  d = rotr64(d ^ a, 32);
  c = c + d + 2 * uint64_t{static_cast<uint32_t>(c)} * static_cast<uint32_t>(d);
  b = rotr64(b ^ c, 24);
  a = a + b + 2 * uint64_t{static_cast<uint32_t>(a)} * static_cast<uint32_t>(b);
  d = rotr64(d ^ a, 16);
  c = c + d + 2 * uint64_t{static_cast<uint32_t>(c)} * static_cast<uint32_t>(d);
  b = rotr64(b ^ c, 63);
}
[[gnu::always_inline]] inline void argon_p(uint64_t* z, uint32_t i0, uint32_t step, uint32_t inner) {
  // The sixteen words of one row (step 1 between neighbours) or one column (pairs 16 apart).
  uint64_t* v[16];
  for (uint32_t i = 0; i < 16; ++i) v[i] = z + i0 + (i / 2) * step + (i & 1) * inner;
  argon_gb(*v[0], *v[4], *v[8], *v[12]);
  argon_gb(*v[1], *v[5], *v[9], *v[13]);
  argon_gb(*v[2], *v[6], *v[10], *v[14]);
  argon_gb(*v[3], *v[7], *v[11], *v[15]);
  argon_gb(*v[0], *v[5], *v[10], *v[15]);
  argon_gb(*v[1], *v[6], *v[11], *v[12]);
  argon_gb(*v[2], *v[7], *v[8], *v[13]);
  argon_gb(*v[3], *v[4], *v[9], *v[14]);
}

// The compression function G (section 3.5): out = P(x ^ y) ^ x ^ y, and with `mix` also ^ what out held (passes after the first).
void argon_g(ArrayView<const uint64_t> x, ArrayView<const uint64_t> y, ArrayView<uint64_t> out, bool mix) {
  uint64_t r[kArgonBlockWords], z[kArgonBlockWords];
  for (uint32_t i = 0; i < kArgonBlockWords; ++i) z[i] = r[i] = x[i] ^ y[i];
  for (uint32_t row = 0; row < 8; ++row) argon_p(z, row * 16, 2, 1);
  for (uint32_t column = 0; column < 8; ++column) argon_p(z, column * 2, 16, 1);
  const uint64_t keep = 0 - uint64_t{mix};
  for (uint32_t i = 0; i < kArgonBlockWords; ++i) out[i] = (out[i] & keep) ^ z[i] ^ r[i];
}

}  // namespace

bool argon2(const Argon2Parameters& parameters, allocators::IAllocator& allocator, ByteView out) {
  const uint32_t lanes = parameters.lanes, passes = parameters.passes;
  if (lanes == 0 || lanes > 0xFFFFFF || passes == 0 || out.size() < 4 || out.size() > 0xFFFFFFFFull) [[unlikely]] return false;
  if (parameters.memory_kib / 8 < lanes) [[unlikely]] return false;
  if (parameters.password.size() > 0xFFFFFFFFull || parameters.salt.size() > 0xFFFFFFFFull || parameters.secret.size() > 0xFFFFFFFFull ||
      parameters.associated_data.size() > 0xFFFFFFFFull || static_cast<uint8_t>(parameters.kind) > 2) [[unlikely]] {
    return false;
  }
  const uint32_t segment = parameters.memory_kib / (kArgonSlices * lanes);   // blocks in a slice of a lane
  const uint32_t lane_length = segment * kArgonSlices;
  const uint64_t blocks = uint64_t{lane_length} * lanes;
  Scratch<uint64_t> memory(allocator, blocks * kArgonBlockWords);
  if (memory.view.empty()) [[unlikely]] return false;
  const auto block = [&](uint32_t lane, uint32_t column) { return memory.view.subview((uint64_t{lane} * lane_length + column) * kArgonBlockWords, kArgonBlockWords); };

  // H0, and the first two blocks of every lane from it.
  uint8_t h0[64 + 8];
  {
    Blake2b h(64);
    blake_le32(h, lanes);
    blake_le32(h, static_cast<uint32_t>(out.size()));
    blake_le32(h, parameters.memory_kib);
    blake_le32(h, passes);
    blake_le32(h, kArgonVersion);
    blake_le32(h, static_cast<uint32_t>(parameters.kind));
    const ConstByteView parts[4] = {parameters.password, parameters.salt, parameters.secret, parameters.associated_data};
    for (const ConstByteView part : parts) {
      blake_le32(h, static_cast<uint32_t>(part.size()));
      h.update(part);
    }
    h.finish(h0);
  }
  uint8_t bytes[kArgonBlockBytes];
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    store_le32(h0 + 68, lane);
    for (uint32_t column = 0; column < 2; ++column) {
      store_le32(h0 + 64, column);
      argon_hash(ConstByteView(h0, 72), ConstByteView(), ByteView(bytes, kArgonBlockBytes));
      const ArrayView<uint64_t> to = block(lane, column);
      for (uint32_t i = 0; i < kArgonBlockWords; ++i) to[i] = load_le64(bytes + 8 * i);
    }
  }
  wipe(ByteView(h0, sizeof h0));

  uint64_t zero[kArgonBlockWords] = {}, input[kArgonBlockWords] = {}, addresses[kArgonBlockWords] = {};
  for (uint32_t pass = 0; pass < passes; ++pass) {
    for (uint32_t slice = 0; slice < kArgonSlices; ++slice) {
      // Argon2i takes the reference blocks from a counter, Argon2d from the data, Argon2id from a counter in the first half of the first pass.
      const bool independent = parameters.kind == Argon2Kind::I || (parameters.kind == Argon2Kind::Id && pass == 0 && slice < 2);
      for (uint32_t lane = 0; lane < lanes; ++lane) {
        const auto next_addresses = [&] {
          ++input[6];
          argon_g(ArrayView<const uint64_t>(zero), ArrayView<const uint64_t>(input), ArrayView<uint64_t>(addresses), false);
          argon_g(ArrayView<const uint64_t>(zero), ArrayView<const uint64_t>(addresses), ArrayView<uint64_t>(addresses), false);
        };
        const uint32_t start = (pass == 0 && slice == 0) ? 2 : 0;
        if (independent) {
          for (uint64_t& w : input) w = 0;
          input[0] = pass;
          input[1] = lane;
          input[2] = slice;
          input[3] = blocks;
          input[4] = passes;
          input[5] = static_cast<uint64_t>(parameters.kind);
          if (start != 0) next_addresses();
        }
        for (uint32_t index = start; index < segment; ++index) {
          const uint32_t column = slice * segment + index;
          const uint32_t previous = column == 0 ? lane_length - 1 : column - 1;
          uint64_t random;
          if (independent) {
            if (index % kArgonBlockWords == 0) next_addresses();
            random = addresses[index % kArgonBlockWords];
          } else {
            random = block(lane, previous)[0];
          }
          const uint32_t j1 = static_cast<uint32_t>(random), j2 = static_cast<uint32_t>(random >> 32);
          const uint32_t reference_lane = (pass == 0 && slice == 0) ? lane : j2 % lanes;
          // How many blocks may be referenced (section 3.4.1.1): everything finished in this lane but the previous block, or the
          // finished slices of another lane.
          const bool same = reference_lane == lane;
          uint32_t area = pass == 0 ? slice * segment : lane_length - segment;
          area = same ? area + index - 1 : area - (index == 0);
          const uint64_t x = (uint64_t{j1} * j1) >> 32;
          const uint64_t y = (uint64_t{area} * x) >> 32;
          const uint64_t z = uint64_t{area} - 1 - y;
          const uint32_t first = (pass == 0 || slice == kArgonSlices - 1) ? 0 : (slice + 1) * segment;
          const uint32_t reference = static_cast<uint32_t>((first + z) % lane_length);
          argon_g(block(lane, previous), block(reference_lane, reference), block(lane, column), pass != 0);
        }
      }
    }
  }
  // The tag: H' of the last column's blocks, XORed over the lanes.
  uint64_t last[kArgonBlockWords] = {};
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    const ArrayView<uint64_t> b = block(lane, lane_length - 1);
    for (uint32_t i = 0; i < kArgonBlockWords; ++i) last[i] ^= b[i];
  }
  for (uint32_t i = 0; i < kArgonBlockWords; ++i) store_le64(bytes + 8 * i, last[i]);
  argon_hash(ConstByteView(bytes, kArgonBlockBytes), ConstByteView(), out);
  wipe(ByteView(bytes, sizeof bytes));
  wipe_object(last);        // (plain integers)
  wipe_object(input);
  wipe_object(addresses);
  return true;
}

}  // namespace crypto
